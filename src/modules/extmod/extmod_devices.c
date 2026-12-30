#include "extmod_app.h"

#include <stdio.h>
#include <string.h>

#include "core_sdk/dialog.h"

/* ---- GPS ------------------------------------------------------------------ */

static const extmod_chip_t s_gps_chip[] = {
    {"GPS", "gps"}
};

static bool extmod_app__gps_summary(const char *id, const char *type, char *out, size_t size) {
    (void)type;
    bruce_gps_wiring_t wiring;
    if (!external_modules__gps_saved(id, &wiring)) return false;
    if (wiring.tx >= 0) snprintf(out, size, "RX%d TX%d", wiring.rx, wiring.tx);
    else snprintf(out, size, "RX%d", wiring.rx);
    return true;
}

static void extmod_app__gps_edit(const char *id, bool is_new) {
    bruce_gps_wiring_t preset, wiring;
    if (external_modules__gps_preset(&preset) == NULL) return;
    if (is_new || !external_modules__gps_saved(id, &wiring)) wiring = preset;
    for (;;) {
        extmod_field_t fields[] = {
            {.label = "Bruce RX GPIO", .kind = EXTMOD_FIELD_PIN, .value = &wiring.rx},
            {.label = "Bruce TX GPIO", .kind = EXTMOD_FIELD_PIN_OUT, .optional = true, .value = &wiring.tx},
            {.label = "Baud rate",
             .range = "1200 to 460800",
             .min = 1200,
             .max = 460800,
             .kind = EXTMOD_FIELD_NUMBER,
             .value = &wiring.baud},
        };
        extmod_editor_t editor = {
            .title = "GPS (UART)",
            .message = "3.3 V logic, common ground",
            .fields = fields,
            .field_count = 3,
            .allow_preset = true,
            .allow_test = true,
            .allow_delete = !is_new
        };
        bruce_result_t result;
        switch (extmod_app__editor(&editor)) {
            case EXTMOD_ACTION_BACK: return;
            case EXTMOD_ACTION_MODULE:
            case EXTMOD_ACTION_BUS: continue; /* no module/bus row in this category */
            case EXTMOD_ACTION_PRESET: wiring = preset; continue;
            case EXTMOD_ACTION_TEST:
                dialog__message_show(BRUCE_DIALOG_INFO, "GPS test", "Listening for NMEA...");
                result = external_modules__gps_test(&wiring);
                dialog__message(
                    result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_WARNING,
                    "GPS test",
                    result == BRUCE_OK            ? "GPS receiver detected"
                    : result == BRUCE_ERR_TIMEOUT ? "No NMEA received. Check wiring and baud rate."
                                                  : result__to_string(result)
                );
                continue;
            case EXTMOD_ACTION_DELETE:
                result = external_modules__gps_save(id, NULL);
                dialog__message(
                    result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR,
                    "External GPS",
                    result == BRUCE_OK ? "Removed. Applies after restart." : result__to_string(result)
                );
                return;
            case EXTMOD_ACTION_SAVE:
                result = external_modules__gps_save(id, &wiring);
                dialog__message(
                    result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR,
                    "External GPS",
                    result == BRUCE_OK                     ? "Saved. Enabled after restart."
                    : result == BRUCE_ERR_BUSY             ? "Pins are already in use."
                    : result == BRUCE_ERR_INVALID_ARGUMENT ? "Check the GPIO numbers and baud rate."
                                                           : result__to_string(result)
                );
                if (result == BRUCE_OK) return;
                continue;
        }
    }
}

void extmod_app__gps(void) {
    if (external_modules__gps_preset(NULL) == NULL) {
        dialog__message(
            BRUCE_DIALOG_INFO, "GPS (UART)", "External GPS wiring is unavailable for this board."
        );
        return;
    }
    for (;;) {
        char id[BRUCE_EXTERNAL_ID_MAX];
        extmod_pick_t pick = extmod_app__instance_list(
            "GPS (UART)", s_gps_chip, 1, extmod_app__gps_summary, NULL, 0, id, sizeof(id), NULL
        );
        if (pick == EXTMOD_PICK_BACK) return;
        if (pick == EXTMOD_PICK_ADD) external_modules__new_id("gps", id, sizeof(id));
        extmod_app__gps_edit(id, pick == EXTMOD_PICK_ADD);
    }
}

/* ---- Radio (CC1101 / NRF24) ----------------------------------------------- */

static bool extmod_app__radio_summary(const char *id, const char *type, char *out, size_t size) {
    (void)type;
    bruce_external_radio_t radio;
    bruce_radio_wiring_t wiring;
    if (!external_modules__radio_wiring_saved(id, &radio, &wiring)) return false;
    snprintf(out, size, "CS%d CTL%d", wiring.cs, wiring.control);
    return true;
}

static void extmod_app__radio_report(const char *id, bruce_external_radio_t radio, const char *title) {
    bool builtin = false;
    bruce_result_t result = external_modules__radio_status(id, radio, &builtin);
    const char *message = result == BRUCE_OK ? (builtin ? "Board radio detected" : "External radio detected")
                          : result == BRUCE_ERR_NOT_FOUND ? "Radio not detected. Check wiring and restart."
                                                          : result__to_string(result);
    dialog__message(result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_INFO, title, message);
}

static void extmod_app__radio_edit(const char *id, bruce_external_radio_t radio, bool is_new) {
    const char *title = radio == BRUCE_EXTERNAL_CC1101 ? "CC1101" : "NRF24";
    const char *control = radio == BRUCE_EXTERNAL_CC1101 ? "GDO0 GPIO" : "CE GPIO";
    bruce_radio_wiring_t preset, wiring;
    bruce_external_radio_t saved;
    if (is_new || !external_modules__radio_wiring_saved(id, &saved, &wiring)) {
        if (external_modules__radio_preset(&preset) != NULL) wiring = preset;
        else wiring = (bruce_radio_wiring_t){-1, -1, -1, -1, -1};
    }
    for (;;) {
        char bus_name[BRUCE_EXTERNAL_ID_MAX];
        extmod_app__spi_bus_name(wiring.sck, wiring.mosi, wiring.miso, bus_name, sizeof(bus_name));
        extmod_field_t fields[] = {
            {.label = "CS GPIO",   .kind = EXTMOD_FIELD_PIN_OUT,  .value = &wiring.cs       },
            {.label = control,
             .value = &wiring.control,
             .kind = radio == BRUCE_EXTERNAL_NRF24 ? EXTMOD_FIELD_PIN_OUT : EXTMOD_FIELD_PIN},
            {.label = "SCK GPIO",  .kind = EXTMOD_FIELD_READONLY, .value = &wiring.sck      },
            {.label = "MOSI GPIO", .kind = EXTMOD_FIELD_READONLY, .value = &wiring.mosi     },
            {.label = "MISO GPIO", .kind = EXTMOD_FIELD_READONLY, .value = &wiring.miso     },
        };
        extmod_editor_t editor = {
            .title = title,
            .message = "Pick an SPI bus, then CS and control",
            .fields = fields,
            .field_count = 5,
            .allow_test = true,
            .allow_delete = !is_new,
            .bus_label = bus_name
        };
        bruce_result_t result;
        switch (extmod_app__editor(&editor)) {
            case EXTMOD_ACTION_BACK: return;
            case EXTMOD_ACTION_MODULE: continue; /* single-chip category: no module row */
            case EXTMOD_ACTION_PRESET: continue;
            case EXTMOD_ACTION_BUS:
                extmod_app__pick_spi_bus(title, &wiring.sck, &wiring.mosi, &wiring.miso);
                continue;
            case EXTMOD_ACTION_TEST: extmod_app__radio_report(id, radio, title); continue;
            case EXTMOD_ACTION_DELETE:
                result = external_modules__radio_wiring_save(id, radio, NULL);
                dialog__message(
                    result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR,
                    title,
                    result == BRUCE_OK ? "Removed. Applies after restart." : result__to_string(result)
                );
                return;
            case EXTMOD_ACTION_SAVE:
                result = external_modules__radio_wiring_save(id, radio, &wiring);
                dialog__message(
                    result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR,
                    title,
                    result == BRUCE_OK                     ? "Saved. Restart to apply."
                    : result == BRUCE_ERR_BUSY             ? "A saved profile already uses these pins."
                    : result == BRUCE_ERR_INVALID_ARGUMENT ? "Choose free, distinct GPIOs."
                                                           : result__to_string(result)
                );
                if (result == BRUCE_OK) return;
                continue;
        }
    }
}

static void extmod_app__radio_builtin_view(bruce_external_radio_t radio, const char *title) {
    const char *name = radio == BRUCE_EXTERNAL_CC1101 ? "cc1101" : "nrf24";
    const char *control = radio == BRUCE_EXTERNAL_CC1101 ? "GDO0 GPIO" : "CE GPIO";
    bruce_radio_wiring_t wiring;
    bool wired = external_modules__radio_builtin_wiring(radio, &wiring);
    extmod_field_t fields[] = {
        {.label = "CS GPIO",   .kind = EXTMOD_FIELD_READONLY, .value = &wiring.cs     },
        {.label = control,     .kind = EXTMOD_FIELD_READONLY, .value = &wiring.control},
        {.label = "SCK GPIO",  .kind = EXTMOD_FIELD_READONLY, .value = &wiring.sck    },
        {.label = "MOSI GPIO", .kind = EXTMOD_FIELD_READONLY, .value = &wiring.mosi   },
        {.label = "MISO GPIO", .kind = EXTMOD_FIELD_READONLY, .value = &wiring.miso   },
    };
    extmod_editor_t editor = {
        .title = title,
        .message = "Built into this board",
        .fields = wired ? fields : NULL,
        .field_count = wired ? 5 : 0,
        .read_only = true,
        .allow_test = true
    };
    while (extmod_app__editor(&editor) == EXTMOD_ACTION_TEST) extmod_app__radio_report(name, radio, title);
}

void extmod_app__radio(bruce_external_radio_t radio, const char *title) {
    const char *type = radio == BRUCE_EXTERNAL_CC1101 ? "cc1101" : "nrf24";
    bool builtin = external_modules__radio_builtin(radio);
    const extmod_chip_t chips[] = {
        {title, type}
    };
    const extmod_builtin_t builtins[] = {
        {title, "Built-in"}
    };
    for (;;) {
        char id[BRUCE_EXTERNAL_ID_MAX];
        size_t index = 0;
        extmod_pick_t pick = extmod_app__instance_list(
            title,
            chips,
            1,
            extmod_app__radio_summary,
            builtin ? builtins : NULL,
            builtin ? 1 : 0,
            id,
            sizeof(id),
            &index
        );
        if (pick == EXTMOD_PICK_BACK) return;
        if (pick == EXTMOD_PICK_BUILTIN) {
            extmod_app__radio_builtin_view(radio, title);
            continue;
        }
        if (pick == EXTMOD_PICK_ADD) external_modules__new_id(type, id, sizeof(id));
        extmod_app__radio_edit(id, radio, pick == EXTMOD_PICK_ADD);
    }
}

/* ---- SPI bus category ----------------------------------------------------- */

static bool extmod_app__spi_bus_summary(const char *id, const char *type, char *out, size_t size) {
    (void)type;
    bruce_external_spi_bus_t bus;
    if (!external_modules__spi_bus_saved(id, &bus)) return false;
    snprintf(out, size, "%d/%d/%d%s", bus.sck, bus.mosi, bus.miso, bus.software ? " soft" : "");
    return true;
}

static void extmod_app__spi_bus_view(const bruce_external_spi_bus_t *board) {
    bruce_external_spi_bus_t bus = *board;
    extmod_field_t fields[] = {
        {.label = "SCK GPIO",  .kind = EXTMOD_FIELD_READONLY, .value = &bus.sck },
        {.label = "MOSI GPIO", .kind = EXTMOD_FIELD_READONLY, .value = &bus.mosi},
        {.label = "MISO GPIO", .kind = EXTMOD_FIELD_READONLY, .value = &bus.miso},
    };
    extmod_editor_t editor = {
        .title = "SPI bus",
        .message = "Defined by this board",
        .fields = fields,
        .field_count = 3,
        .read_only = true
    };
    extmod_app__editor(&editor);
}

static const char *const extmod_app__spi_bus_modes[] = {"Hardware host", "Software (bit-bang)"};

static void extmod_app__spi_bus_edit(const char *id, bool is_new) {
    bruce_external_spi_bus_t bus = {.sck = -1, .mosi = -1, .miso = -1};
    if (!is_new) external_modules__spi_bus_saved(id, &bus);
    int mode = bus.software ? 1 : 0;
    for (;;) {
        extmod_field_t fields[] = {
            {.label = "Type",      .kind = EXTMOD_FIELD_ENUM,    .value = &mode,
             .options = extmod_app__spi_bus_modes, .option_count = 2},
            {.label = "SCK GPIO",  .kind = EXTMOD_FIELD_PIN_OUT, .value = &bus.sck },
            {.label = "MOSI GPIO", .kind = EXTMOD_FIELD_PIN_OUT, .value = &bus.mosi},
            {.label = "MISO GPIO", .kind = EXTMOD_FIELD_PIN,     .value = &bus.miso},
        };
        extmod_editor_t editor = {
            .title = "SPI bus",
            .message = mode ? "Bit-banged on these pins; no host used" : "Bus pins; SPI host auto-assigned",
            .fields = fields,
            .field_count = 4,
            .allow_delete = !is_new
        };
        bruce_result_t result;
        switch (extmod_app__editor(&editor)) {
            case EXTMOD_ACTION_BACK: return;
            case EXTMOD_ACTION_MODULE:
            case EXTMOD_ACTION_BUS:
            case EXTMOD_ACTION_PRESET:
            case EXTMOD_ACTION_TEST: continue;
            case EXTMOD_ACTION_DELETE:
                result = external_modules__spi_bus_save(id, NULL);
                dialog__message(
                    result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR,
                    "SPI bus",
                    result == BRUCE_OK ? "Removed. Applies after restart." : result__to_string(result)
                );
                return;
            case EXTMOD_ACTION_SAVE:
                bus.software = mode != 0;
                result = external_modules__spi_bus_save(id, &bus);
                dialog__message(
                    result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR,
                    "SPI bus",
                    result == BRUCE_OK                     ? "Saved. Restart to apply."
                    : result == BRUCE_ERR_INVALID_ARGUMENT ? "Choose distinct SCK/MOSI/MISO GPIOs."
                                                           : result__to_string(result)
                );
                if (result == BRUCE_OK) return;
                continue;
        }
    }
}

void extmod_app__spi_bus(void) {
    const extmod_chip_t chips[] = {
        {"SPI bus", "spibus"}
    };
    bruce_external_spi_bus_t all[8];
    bruce_external_spi_bus_t board[8];
    char details[8][20];
    extmod_builtin_t builtins[8];
    for (;;) {
        size_t total = external_modules__spi_buses(all, 8);
        size_t nb = 0;
        for (size_t i = 0; i < total; ++i) {
            if (!all[i].from_board) continue;
            board[nb] = all[i];
            snprintf(details[nb], sizeof(details[nb]), "%d/%d/%d", all[i].sck, all[i].mosi, all[i].miso);
            builtins[nb].label = board[nb].name;
            builtins[nb].detail = details[nb];
            ++nb;
        }
        char id[BRUCE_EXTERNAL_ID_MAX];
        size_t index = 0;
        extmod_pick_t pick = extmod_app__instance_list(
            "SPI bus", chips, 1, extmod_app__spi_bus_summary, nb ? builtins : NULL, nb, id, sizeof(id), &index
        );
        if (pick == EXTMOD_PICK_BACK) return;
        if (pick == EXTMOD_PICK_BUILTIN) {
            if (index < nb) extmod_app__spi_bus_view(&board[index]);
            continue;
        }
        if (pick == EXTMOD_PICK_ADD) external_modules__new_id("spibus", id, sizeof(id));
        extmod_app__spi_bus_edit(id, pick == EXTMOD_PICK_ADD);
    }
}
