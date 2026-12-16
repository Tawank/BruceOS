#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core_sdk/config.h"

/* Core-private representation of the configuration singleton. */
#define CONFIG__DIRECTORY "/config"
#define CONFIG__FILE_PATH CONFIG__DIRECTORY "/bruce.conf"

#define CONFIG__WIFI_SSID_MAX_LEN 32
#define CONFIG__WIFI_PASSWORD_MAX_LEN 64
#define CONFIG__WIFI_MAX_CREDENTIALS 8
#define CONFIG__WIFI_MAC_MAX_LEN 17

#define CONFIG__KEYBOARD_LANG_MAX_LEN 15
#define CONFIG__LAUNCHER_APP_MAX_LEN 64
#define CONFIG__HOTKEY_MAX_LEN BRUCE_CONFIG_HOTKEY_MAX_LEN
#define CONFIG__HOTKEY_ACTION_MAX_LEN BRUCE_CONFIG_HOTKEY_ACTION_MAX_LEN
#define CONFIG__HOTKEY_MAX_COUNT BRUCE_CONFIG_HOTKEY_MAX_COUNT

#define CONFIG__STARTUP_APP_MAX_LEN BRUCE_CONFIG_STARTUP_APP_MAX_LEN
#define CONFIG__STARTUP_APP_MAX_COUNT BRUCE_CONFIG_STARTUP_APP_MAX_COUNT

/* In-memory bruce.conf representation. Field names mirror the JSON groups.
 *
 * Every string is a heap-allocated, NUL-terminated `const char *` (no fixed
 * arrays). Ownership rules:
 *   - config__set_ and config__add_ mutators duplicate string inputs; they
 *     never take ownership of caller memory.
 *   - getters returning pointers expose singleton-owned memory. Callers must
 *     not mutate or free it.
 * The max-length macros below (CONFIG__*_MAX_LEN) are validation limits
 * enforced when a value is set, not fixed buffer sizes. */
typedef struct {
    /* Theme / display (RGB565 colors) */
    uint16_t colorPrimary;
    uint16_t colorSecondary;
    uint16_t colorBackground;
    uint16_t colorSurface;
    uint16_t colorText;
    uint16_t colorTextMuted;
    uint16_t colorBorder;
    uint16_t colorSuccess;
    uint16_t colorWarning;
    uint16_t colorError;
    int displayRotation;
    bool displayBufferedRendering;
    bool displayDmaFramebuffer;
    bool displayHighContrast;
    int displayFullRefreshEvery;
    int displayDither;
    int displayUiScale; /* 1-4: multiplies the system UI's text and rows. */

    const char *launcher;

    /* General settings */
    int displayDimTimeout;
    int displaySleepTimeout; /* Seconds idle before suspending; 0 never. */
    int displayBrightness;
    bool timeAutomaticUpdateViaNTP;
    float timeTimezone;
    bool timeDst;
    bool timeClock24hr;
    bool soundEnabled;
    int soundVolume;
    const char *soundOutput; /* Board device names; empty: the board's first. */
    const char *soundInput;
    const char *keyboardLang; /* "QWERTY" | "AZERTY" | "QWERTZ" */
    int keyboardLight;        /* Keyboard backlight, 0-100; 0 off. */
    bruce_config_hotkeys_t hotkeys;

    int ledBrightness;
    bool ledEnabled;
    uint32_t ledColor;
    int ledBlinkEnabled;
    int ledEffect;
    int ledEffectSpeed;
    int ledEffectDirection;

    /* Wi-Fi */
    const char *wifiApSsid;
    const char *wifiApPassword;
    bruce_config_wifi_credential_t wifiCredentials[CONFIG__WIFI_MAX_CREDENTIALS];
    size_t wifiCredentialCount;
    const char *wifiMac;

    /* Storage: where new apps get their appdata folder. */
    bool appdataOnSd;

    /* Cellular modem kept on, so calls come in. */
    bool cellularEnabled;
    /* Mobile data over the modem, and its access point name (empty: the modem's default). */
    bool cellularData;
    const char *cellularApn;

    /* USB mode applied at boot (bruce_usb_mode_t; never Host). */
    int usbBootMode;

    /* Misc */
    bruce_config_startup_apps_t startup;
    int devMode;

} config__t;

/* Loads /config/bruce.conf and creates it with defaults if absent. */
bool config__init(void);
bool config__load(void);
bool config__save(void);
bool config__factory_reset(void);

/* The UI scale (1-4) without applying app config permission, for
 * display__ui_scale(): every app sizes its UI by it. */
int config__get_ui_scale_internal(void);

/* Reads settings needed by Core audio without applying app config permission. */
void config__get_audio_settings(bool *enabled, int *volume);

/* Reads all ten colors Core's own dialog renderer needs to draw any UI
 * chrome (title bars, footers, backgrounds, bordered windows, and a
 * success/warning/error dialog__message() accent) without applying app
 * config permission - see config__get_colors_internal() in config.c for
 * why: the public core_sdk/config.h getters return black (0) when the
 * calling process lacks "config", which would make dialog.c draw every
 * screen - including the permission-request dialog itself - in unreadable
 * black on black. */
void config__get_colors_internal(
    uint16_t *pri, uint16_t *sec, uint16_t *bg, uint16_t *surface, uint16_t *text, uint16_t *text_muted,
    uint16_t *border, uint16_t *success, uint16_t *warning, uint16_t *error
);

/* Colour for text drawn on a `fill` such as a title bar in the primary
 * colour. Normally the text colour; with high contrast on (e.g. e-paper,
 * where text and primary are both black) whichever of text or background
 * stands out more from `fill`. */
uint16_t config__high_contrast_text_on(uint16_t fill);

/* Default appdata location for new apps (core/appdata). */
bool config__get_appdata_on_sd(void);
bruce_result_t config__set_appdata_on_sd(bool value);

/* Whether the cellular modem is on (core/cellular). */
bool config__get_cellular_enabled(void);
bruce_result_t config__set_cellular_enabled(bool value);
bool config__get_cellular_data(void);
bruce_result_t config__set_cellular_data(bool value);
void config__get_cellular_apn(char *out, size_t capacity);
bruce_result_t config__set_cellular_apn(const char *apn);

/* Name of the board's audio output or input to use; empty: its first. */
void config__get_audio_device(bool input, char *out, size_t capacity);
bruce_result_t config__set_audio_device(bool input, const char *name);

/* USB mode applied at boot (core/usb), a bruce_usb_mode_t. */
int config__get_usb_boot_mode(void);
bruce_result_t config__set_usb_boot_mode(int value);

/* Compatibility initializer. New callers should use config__init(). */
void config__init_defaults(void);

/* Wi-Fi AP config, Wi-Fi client credentials, and MAC are public but
 * permanently protected from ELF/JS. See core_sdk/config.h. WebUI's own
 * credentials/sessions live in /config/webui.conf; see core_sdk/app_config.h. */
