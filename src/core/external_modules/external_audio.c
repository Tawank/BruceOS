#include "external_modules.h"

#include <string.h>

#include "core_sdk/external_modules.h"
#include "core_sdk/permission.h"
#include "hal/drivers/audio/i2s.h"
#include "hal/drivers/audio/pdm_mic.h"
#include "hal/hal_gpio.h"

#include "driver/gpio.h"

/* External audio devices are registered straight into the audio HAL: an I2S
 * speaker (i2s_audio_driver, bclk/lrclk/data) or a PDM microphone (pdm_mic_driver,
 * clock/data). Once registered they appear in audio__outputs()/audio__inputs()
 * like the board's own, so nothing else here drives them. Peripherals are limited
 * (PDM uses I2S port 0; the I2S speaker another port), so only a few register. */

#define EXTERNAL_SPEAKER_SLOTS 2
#define EXTERNAL_MIC_SLOTS 2

typedef struct {
    char name[BRUCE_EXTERNAL_ID_SIZE];
    hal_pin_map_t pins[3];
    hal_device_state_t state;
    hal_device_t device;
    bool used;
} external_speaker_t;

typedef struct {
    char name[BRUCE_EXTERNAL_ID_SIZE];
    hal_pin_map_t pins[2];
    hal_device_state_t state;
    hal_device_t device;
    bool used;
} external_mic_t;

static external_speaker_t s_speakers[EXTERNAL_SPEAKER_SLOTS];
static external_mic_t s_mics[EXTERNAL_MIC_SLOTS];

static bool external_modules__speaker_valid(const bruce_external_speaker_t *w) {
    return GPIO_IS_VALID_OUTPUT_GPIO(w->bclk) && GPIO_IS_VALID_OUTPUT_GPIO(w->lrclk) &&
           GPIO_IS_VALID_OUTPUT_GPIO(w->data) && w->bclk != w->lrclk && w->bclk != w->data &&
           w->lrclk != w->data;
}

static bool external_modules__mic_valid(const bruce_external_microphone_t *w) {
    return GPIO_IS_VALID_OUTPUT_GPIO(w->clock) && GPIO_IS_VALID_GPIO(w->data) && w->clock != w->data;
}

bool external_modules__speaker_saved(const char *id, bruce_external_speaker_t *out) {
    if (id == NULL || out == NULL) return false;
    cJSON *profile = external_modules__config_get(id);
    const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(profile, "type"));
    bruce_external_speaker_t w = {0};
    bool valid = type != NULL && strcmp(type, "i2sout") == 0 &&
                 external_modules__config_int(profile, "bclk", &w.bclk) &&
                 external_modules__config_int(profile, "lrclk", &w.lrclk) &&
                 external_modules__config_int(profile, "data", &w.data);
    cJSON_Delete(profile);
    if (!valid || !external_modules__speaker_valid(&w)) return false;
    *out = w;
    return true;
}

bruce_result_t external_modules__speaker_save(const char *id, const bruce_external_speaker_t *wiring) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_CONFIG);
    if (permission != BRUCE_OK) return permission;
    if (id == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (wiring == NULL) return external_modules__config_set(id, NULL);
    if (!external_modules__speaker_valid(wiring)) return BRUCE_ERR_INVALID_ARGUMENT;
    if (external_modules__gpio_blocked(wiring->bclk) || external_modules__gpio_blocked(wiring->lrclk) ||
        external_modules__gpio_blocked(wiring->data))
        return BRUCE_ERR_BUSY;
    cJSON *profile = cJSON_CreateObject();
    if (cJSON_AddStringToObject(profile, "type", "i2sout") &&
        cJSON_AddNumberToObject(profile, "bclk", wiring->bclk) &&
        cJSON_AddNumberToObject(profile, "lrclk", wiring->lrclk) &&
        cJSON_AddNumberToObject(profile, "data", wiring->data))
        return external_modules__config_set(id, profile);
    cJSON_Delete(profile);
    return BRUCE_ERR_NO_MEMORY;
}

bool external_modules__microphone_saved(const char *id, bruce_external_microphone_t *out) {
    if (id == NULL || out == NULL) return false;
    cJSON *profile = external_modules__config_get(id);
    const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(profile, "type"));
    bruce_external_microphone_t w = {0};
    bool valid = type != NULL && strcmp(type, "pdmmic") == 0 &&
                 external_modules__config_int(profile, "clock", &w.clock) &&
                 external_modules__config_int(profile, "data", &w.data);
    cJSON_Delete(profile);
    if (!valid || !external_modules__mic_valid(&w)) return false;
    *out = w;
    return true;
}

bruce_result_t external_modules__microphone_save(const char *id, const bruce_external_microphone_t *wiring) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_CONFIG);
    if (permission != BRUCE_OK) return permission;
    if (id == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (wiring == NULL) return external_modules__config_set(id, NULL);
    if (!external_modules__mic_valid(wiring)) return BRUCE_ERR_INVALID_ARGUMENT;
    if (external_modules__gpio_blocked(wiring->clock) || external_modules__gpio_blocked(wiring->data))
        return BRUCE_ERR_BUSY;
    cJSON *profile = cJSON_CreateObject();
    if (cJSON_AddStringToObject(profile, "type", "pdmmic") &&
        cJSON_AddNumberToObject(profile, "clock", wiring->clock) &&
        cJSON_AddNumberToObject(profile, "data", wiring->data))
        return external_modules__config_set(id, profile);
    cJSON_Delete(profile);
    return BRUCE_ERR_NO_MEMORY;
}

void external_modules__audio_init(void) {
    external_config_entry_t entries[HAL_EXTERNAL_INSTANCES_MAX];
    size_t count = external_modules__config_list(entries, HAL_EXTERNAL_INSTANCES_MAX);
    size_t speaker = 0, mic = 0;
    for (size_t e = 0; e < count; ++e) {
        if (strcmp(entries[e].type, "i2sout") == 0 && speaker < EXTERNAL_SPEAKER_SLOTS) {
            bruce_external_speaker_t w;
            if (!external_modules__speaker_saved(entries[e].id, &w) || hal_device_find(entries[e].id) != NULL)
                continue;
            external_speaker_t *s = &s_speakers[speaker];
            strlcpy(s->name, entries[e].id, sizeof(s->name));
            s->pins[0] = (hal_pin_map_t){.role = "bclk", .pin = HAL_SOC_PIN(w.bclk)};
            s->pins[1] = (hal_pin_map_t){.role = "lrclk", .pin = HAL_SOC_PIN(w.lrclk)};
            s->pins[2] = (hal_pin_map_t){.role = "data", .pin = HAL_SOC_PIN(w.data)};
            s->device = (hal_device_t){
                .name = s->name,
                .driver = &i2s_audio_driver,
                .pins = s->pins,
                .pin_count = 3,
                .optional = true,
                .state = &s->state
            };
            if (hal__register_external(&s->device) == BRUCE_OK) {
                s->used = true;
                ++speaker;
            }
        } else if (strcmp(entries[e].type, "pdmmic") == 0 && mic < EXTERNAL_MIC_SLOTS) {
            bruce_external_microphone_t w;
            if (!external_modules__microphone_saved(entries[e].id, &w) ||
                hal_device_find(entries[e].id) != NULL)
                continue;
            external_mic_t *m = &s_mics[mic];
            strlcpy(m->name, entries[e].id, sizeof(m->name));
            m->pins[0] = (hal_pin_map_t){.role = "clock", .pin = HAL_SOC_PIN(w.clock)};
            m->pins[1] = (hal_pin_map_t){.role = "data", .pin = HAL_SOC_PIN(w.data)};
            m->device = (hal_device_t){
                .name = m->name,
                .driver = &pdm_mic_driver,
                .pins = m->pins,
                .pin_count = 2,
                .optional = true,
                .state = &m->state
            };
            if (hal__register_external(&m->device) == BRUCE_OK) {
                m->used = true;
                ++mic;
            }
        }
    }
}
