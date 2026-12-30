#include "extmod_app.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

/* Common serial rates offered as a list instead of a free-form number. Capped at
 * eight because the editor's ENUM chooser shows at most that many options. */
static const char *const EXTMOD_BAUD_LABELS[] = {"1200",  "2400",  "4800",   "9600",
                                                 "19200", "38400", "57600",  "115200"};
static const int EXTMOD_BAUD_VALUES[] = {1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200};
#define EXTMOD_BAUD_COUNT (sizeof(EXTMOD_BAUD_VALUES) / sizeof(EXTMOD_BAUD_VALUES[0]))

/* Nearest list entry to a stored baud (defaults to 9600 for an odd saved value). */
static int extmod_app__baud_index(int baud) {
    int best = 3; /* 9600 */
    int best_diff = -1;
    for (size_t i = 0; i < EXTMOD_BAUD_COUNT; ++i) {
        int diff = abs(EXTMOD_BAUD_VALUES[i] - baud);
        if (best_diff < 0 || diff < best_diff) {
            best_diff = diff;
            best = (int)i;
        }
    }
    return best;
}

static const char *extmod_app__port_type(bruce_external_port_t type) {
    return type == BRUCE_EXTERNAL_SPI ? "spi" : type == BRUCE_EXTERNAL_CH9329 ? "ch9329" : "uart";
}

static bruce_external_port_t extmod_app__port_enum(const char *type) {
    if (strcmp(type, "spi") == 0) return BRUCE_EXTERNAL_SPI;
    if (strcmp(type, "ch9329") == 0) return BRUCE_EXTERNAL_CH9329;
    return BRUCE_EXTERNAL_UART;
}

static bool extmod_app__port_summary(const char *id, const char *type, char *out, size_t size) {
    bruce_external_port_t port = extmod_app__port_enum(type);
    bruce_external_port_wiring_t wiring;
    if (!external_modules__port_saved(id, port, &wiring)) return false;
    if (port == BRUCE_EXTERNAL_SPI) snprintf(out, size, "CS%d %dkHz", wiring.cs, wiring.clock_khz);
    else snprintf(out, size, "RX%d TX%d", wiring.rx, wiring.tx);
    return true;
}

static void extmod_app__port_test(bruce_external_port_t type, const char *title) {
    bruce_result_t result = external_modules__port_status(type);
    const char *message = result__to_string(result);
    if (result == BRUCE_OK) {
        if (type == BRUCE_EXTERNAL_CH9329) message = "CH9329 responded to the chip information request.";
        else if (type == BRUCE_EXTERNAL_SPI) message = "SPI bus and chip select opened successfully.";
        else message = "UART opened successfully.";
    } else if (result == BRUCE_ERR_NOT_FOUND) {
        message = "No active profile. Save wiring and restart.";
    } else if (result == BRUCE_ERR_TIMEOUT) {
        message = "No CH9329 reply. Check power, wiring and baud.";
    }
    dialog__message(result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_INFO, title, message);
}

static void extmod_app__port_report(bruce_external_port_t type, const char *title, bruce_result_t result) {
    dialog__message(
        result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR,
        title,
        result == BRUCE_OK                     ? "Saved. Restart to apply."
        : result == BRUCE_ERR_BUSY             ? "Pins or the UART controller are already in use."
        : result == BRUCE_ERR_INVALID_ARGUMENT ? "Check GPIO numbers and choose distinct pins."
                                               : result__to_string(result)
    );
}

static void
extmod_app__port_edit(const char *id, bruce_external_port_t type, const char *title, bool is_new) {
    bool spi = type == BRUCE_EXTERNAL_SPI;
    bruce_external_port_wiring_t preset, wiring;
    bool have_preset = external_modules__port_preset(type, &preset) != NULL;
    if (!spi && !have_preset) return; /* UART needs a board port */
    if (is_new || !external_modules__port_saved(id, type, &wiring)) {
        if (have_preset) wiring = preset;
        else
            wiring = (bruce_external_port_wiring_t){
                .sck = -1, .mosi = -1, .miso = -1, .cs = -1, .clock_khz = 1000, .mode = 0
            };
    }
    for (;;) {
        char bus_name[BRUCE_EXTERNAL_ID_MAX];
        extmod_app__spi_bus_name(wiring.sck, wiring.mosi, wiring.miso, bus_name, sizeof(bus_name));
        extmod_field_t spi_fields[] = {
            {.label = "CS GPIO", .kind = EXTMOD_FIELD_PIN_OUT, .value = &wiring.cs},
            {.label = "Clock (kHz)",
             .range = "100 to 40000",
             .min = 100,
             .max = 40000,
             .kind = EXTMOD_FIELD_NUMBER,
             .value = &wiring.clock_khz},
            {.label = "SPI mode",
             .range = "0 to 3",
             .min = 0,
             .max = 3,
             .kind = EXTMOD_FIELD_NUMBER,
             .value = &wiring.mode},
            {.label = "SCK GPIO", .kind = EXTMOD_FIELD_READONLY, .value = &wiring.sck},
            {.label = "MOSI GPIO", .kind = EXTMOD_FIELD_READONLY, .value = &wiring.mosi},
            {.label = "MISO GPIO", .kind = EXTMOD_FIELD_READONLY, .value = &wiring.miso},
        };
        int baud_index = spi ? 0 : extmod_app__baud_index(wiring.baud);
        extmod_field_t uart_fields[] = {
            {.label = "Bruce RX GPIO", .kind = EXTMOD_FIELD_PIN, .value = &wiring.rx},
            {.label = "Bruce TX GPIO", .kind = EXTMOD_FIELD_PIN_OUT, .value = &wiring.tx},
            {.label = "Baud rate",
             .kind = EXTMOD_FIELD_ENUM,
             .value = &baud_index,
             .options = EXTMOD_BAUD_LABELS,
             .option_count = EXTMOD_BAUD_COUNT},
        };
        extmod_editor_t editor = {
            .title = title,
            .message = spi ? "Pick an SPI bus, then CS" : "3.3 V logic, common ground",
            .fields = spi ? spi_fields : uart_fields,
            .field_count = spi ? 6 : 3,
            .allow_preset = !spi && have_preset,
            .allow_test = true,
            .allow_delete = !is_new,
            .bus_label = spi ? bus_name : NULL
        };
        bruce_result_t result;
        extmod_action_t action = extmod_app__editor(&editor);
        if (!spi) wiring.baud = EXTMOD_BAUD_VALUES[baud_index];
        switch (action) {
            case EXTMOD_ACTION_BACK: return;
            case EXTMOD_ACTION_MODULE: continue; /* no module row in this category */
            case EXTMOD_ACTION_BUS:
                extmod_app__pick_spi_bus(title, &wiring.sck, &wiring.mosi, &wiring.miso);
                continue;
            case EXTMOD_ACTION_PRESET: wiring = preset; continue;
            case EXTMOD_ACTION_TEST: extmod_app__port_test(type, title); continue;
            case EXTMOD_ACTION_DELETE:
                result = external_modules__port_save(id, type, NULL);
                dialog__message(
                    result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR,
                    title,
                    result == BRUCE_OK ? "Removed. Applies after restart." : result__to_string(result)
                );
                return;
            case EXTMOD_ACTION_SAVE:
                result = external_modules__port_save(id, type, &wiring);
                extmod_app__port_report(type, title, result);
                if (result == BRUCE_OK) return;
                continue;
        }
    }
}

void extmod_app__port(bruce_external_port_t type, const char *title) {
    bruce_external_port_wiring_t preset;
    if (external_modules__port_preset(type, &preset) == NULL) {
        dialog__message(BRUCE_DIALOG_INFO, title, "This board has no wiring preset for this module.");
        return;
    }
    const char *name = extmod_app__port_type(type);
    const extmod_chip_t chips[] = {
        {title, name}
    };
    for (;;) {
        char id[BRUCE_EXTERNAL_ID_MAX];
        extmod_pick_t pick = extmod_app__instance_list(
            title, chips, 1, extmod_app__port_summary, NULL, 0, id, sizeof(id), NULL
        );
        if (pick == EXTMOD_PICK_BACK) return;
        if (pick == EXTMOD_PICK_ADD) external_modules__new_id(name, id, sizeof(id));
        extmod_app__port_edit(id, type, title, pick == EXTMOD_PICK_ADD);
    }
}
