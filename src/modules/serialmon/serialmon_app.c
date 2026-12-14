#include "serialmon_app.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "args.h"
#include "core_sdk/app_runner.h"
#include "core_sdk/device.h"
#include "core_sdk/dialog.h"
#include "core_sdk/process.h"
#include "core_sdk/result.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"
#include "core_sdk/tty.h"
#include "core_sdk/usb.h"
#include "core_sdk/usb_serial.h"

#define SERIALMON__BUFFER 256u
#define SERIALMON__READ_MS 20u
/* Between looks for an adapter while none is plugged in. */
#define SERIALMON__FIND_MS 500u
/* Host mode enumerating a device that was already plugged in. */
#define SERIALMON__HOST_SETTLE_MS 1500u
#define SERIALMON__RESET_MS 100u
#define SERIALMON__EXIT_BYTE 0x1du /* Ctrl+] */

typedef enum {
    SERIALMON__EOL_CRLF,
    SERIALMON__EOL_CR,
    SERIALMON__EOL_LF,
    SERIALMON__EOL_NONE,
} serialmon__eol_t;

typedef struct {
    bruce_usb_serial_config_t line;
    serialmon__eol_t eol;
    bool echo;
    bool reset;
} serialmon__options_t;

static const uint32_t s_bauds[] = {300, 1200, 2400, 4800, 9600, 19200, 38400, 57600, 74880, 115200, 230400,
                                   250000, 460800, 500000, 921600, 1000000, 2000000};

static const char *serialmon__error(bruce_result_t result) {
    switch (result) {
        case BRUCE_ERR_UNSUPPORTED: return "This device has no USB host port";
        case BRUCE_ERR_BUSY: return "Another app is using the USB serial adapter";
        case BRUCE_ERR_NO_MEMORY: return "Out of memory";
        default: return result__to_string(result);
    }
}

/* Puts the port in Host mode if it isn't: the adapter is a USB device. */
static bruce_result_t serialmon__host(void) {
    if (usb__mode() == BRUCE_USB_MODE_HOST) return BRUCE_OK;
    stdio__printf("Switching USB to Host mode\r\n");
    bruce_result_t result = usb__set_mode(BRUCE_USB_MODE_HOST);
    if (result == BRUCE_ERR_BUSY && usb__mode() == BRUCE_USB_MODE_CONSOLE) {
        stdio__printf("Unplug the computer or charger first\r\n");
        return result;
    }
    if (result != BRUCE_OK) return result;
    return runtime__delay(SERIALMON__HOST_SETTLE_MS);
}

/* Ctrl+] or a signal (the terminal's back gesture) ends the monitor. */
static bool serialmon__should_exit(const char *input, size_t size) {
    if (process__current_signal() != 0) return true;
    return input != NULL && memchr(input, SERIALMON__EXIT_BYTE, size) != NULL;
}

/* With nothing connected to send them to, Ctrl+C, Ctrl+D and Esc quit too. */
static bool serialmon__should_stop_waiting(const char *input, size_t size) {
    if (serialmon__should_exit(input, size)) return true;
    /* An arrow key also starts with Esc, but is longer. */
    return memchr(input, 0x03, size) != NULL || memchr(input, 0x04, size) != NULL || (size == 1 && input[0] == 0x1b);
}

/* Waits until an adapter can be opened; false when the user quits first. */
static bool serialmon__wait_for_adapter(const serialmon__options_t *opts, bruce_result_t *out_result) {
    bool announced = false;
    for (;;) {
        if (usb__mode() != BRUCE_USB_MODE_HOST) {
            *out_result = serialmon__host();
            if (*out_result != BRUCE_OK) return false;
        }
        bruce_result_t result = usb_serial__open(&opts->line);
        if (result == BRUCE_OK) {
            *out_result = BRUCE_OK;
            return true;
        }
        if (result != BRUCE_ERR_NOT_FOUND) {
            *out_result = result;
            return false;
        }
        if (!announced) {
            stdio__printf("Waiting for a USB serial adapter... (Ctrl+] to quit)\r\n");
            announced = true;
        }
        for (uint32_t waited = 0; waited < SERIALMON__FIND_MS; waited += SERIALMON__READ_MS) {
            char input[16];
            size_t size = 0;
            (void)stdio__read(input, sizeof(input), 0, &size);
            if (serialmon__should_stop_waiting(input, size)) {
                *out_result = BRUCE_OK;
                return false;
            }
            if (runtime__delay(SERIALMON__READ_MS) != BRUCE_OK) {
                *out_result = BRUCE_ERR_CANCELLED;
                return false;
            }
        }
    }
}

/* ESP32 auto-reset (EN on RTS while DTR is off) and Arduino (a DTR edge). */
static void serialmon__reset_target(void) {
    (void)usb_serial__set_lines(false, true);
    (void)runtime__delay(SERIALMON__RESET_MS);
    (void)usb_serial__set_lines(true, true);
}

/* Sends what was typed, Enter as the chosen line ending. */
static bruce_result_t serialmon__send(const serialmon__options_t *opts, const char *input, size_t size) {
    char out[SERIALMON__BUFFER * 2];
    size_t out_size = 0;
    for (size_t i = 0; i < size; ++i) {
        char c = input[i];
        if (c == '\r' || c == '\n') {
            if (c == '\n' && i > 0 && input[i - 1] == '\r') continue;
            if (opts->eol == SERIALMON__EOL_CRLF || opts->eol == SERIALMON__EOL_CR) out[out_size++] = '\r';
            if (opts->eol == SERIALMON__EOL_CRLF || opts->eol == SERIALMON__EOL_LF) out[out_size++] = '\n';
            if (opts->echo) (void)stdio__write("\r\n", 2);
        } else {
            out[out_size++] = c;
            if (opts->echo) (void)stdio__write(&c, 1);
        }
    }
    return usb_serial__write(out, out_size);
}

/* Relays until the adapter is unplugged (true: wait for it again) or the user quits. */
static bool serialmon__session(const serialmon__options_t *opts, bruce_result_t *out_result) {
    stdio__printf("Connected to %s at %lu baud. Ctrl+] to quit.\r\n", usb_serial__name(),
                  (unsigned long)opts->line.baud);
    if (opts->reset) serialmon__reset_target();
    for (;;) {
        char received[SERIALMON__BUFFER];
        size_t received_size = 0;
        bruce_result_t result = usb_serial__read(received, sizeof(received), SERIALMON__READ_MS, &received_size);
        if (result == BRUCE_OK) {
            (void)stdio__write(received, received_size);
        } else if (result == BRUCE_ERR_NOT_FOUND) {
            stdio__printf("\r\n[%s unplugged]\r\n", usb_serial__name());
            usb_serial__close();
            *out_result = BRUCE_OK;
            return true;
        } else if (result != BRUCE_ERR_TIMEOUT) {
            *out_result = result;
            return false;
        }

        char input[SERIALMON__BUFFER];
        size_t input_size = 0;
        result = stdio__read(input, sizeof(input), 0, &input_size);
        if (result != BRUCE_OK && result != BRUCE_ERR_TIMEOUT) input_size = 0;
        if (serialmon__should_exit(input, input_size)) {
            *out_result = BRUCE_OK;
            return false;
        }
        if (input_size > 0) {
            result = serialmon__send(opts, input, input_size);
            if (result != BRUCE_OK && result != BRUCE_ERR_NOT_FOUND) {
                stdio__printf("\r\n[send failed: %s]\r\n", result__to_string(result));
            }
        }
    }
}

static int serialmon__run(const serialmon__options_t *opts) {
    if (!usb_serial__supported()) {
        stdio__printf("serialmon: %s\n", serialmon__error(BRUCE_ERR_UNSUPPORTED));
        return BRUCE_ERR_UNSUPPORTED;
    }
    (void)device__prevent_sleep(true);
    /* Raw: Ctrl+C and the rest go to the target, not to a local SIGINT. */
    (void)tty__set_mode(BRUCE_TTY_MODE_RAW);
    bruce_result_t result = BRUCE_OK;
    while (serialmon__wait_for_adapter(opts, &result)) {
        if (!serialmon__session(opts, &result)) break;
    }
    usb_serial__close();
    (void)tty__set_mode(BRUCE_TTY_MODE_COOKED);
    (void)device__prevent_sleep(false);
    if (result != BRUCE_OK && result != BRUCE_ERR_CANCELLED) stdio__printf("\nserialmon: %s\n", serialmon__error(result));
    return result;
}

static int serialmon__gui(void) {
    if (!usb_serial__supported()) {
        (void)dialog__message(BRUCE_DIALOG_ERROR, "Serial Monitor", serialmon__error(BRUCE_ERR_UNSUPPORTED));
        return BRUCE_ERR_UNSUPPORTED;
    }
    enum { COUNT = sizeof(s_bauds) / sizeof(s_bauds[0]) };
    char labels[COUNT][12];
    bruce_dialog_choice_t choices[COUNT + 1];
    size_t initial = 0;
    for (size_t i = 0; i < COUNT; ++i) {
        snprintf(labels[i], sizeof(labels[i]), "%lu", (unsigned long)s_bauds[i]);
        choices[i] = (bruce_dialog_choice_t){.label = labels[i], .value = labels[i]};
        if (s_bauds[i] == 115200) initial = i;
    }
    choices[COUNT] = (bruce_dialog_choice_t){.label = "Back", .value = "back"};
    size_t selected = initial;
    bruce_result_t result =
        dialog__choice_ex("Serial Monitor: baud rate", NULL, choices, COUNT + 1, &selected, BRUCE_DIALOG_WINDOW);
    if (result == BRUCE_ERR_CANCELLED || (result == BRUCE_OK && selected == COUNT)) return BRUCE_OK;
    if (result != BRUCE_OK) return result;
    char command[48];
    snprintf(command, sizeof(command), "GUI=1 terminal serialmon %s", choices[selected].value);
    return app_runner__run_command(command, BRUCE_LAUNCH_FOREGROUND);
}

static bool serialmon__parse_eol(const char *text, serialmon__eol_t *out) {
    if (strcmp(text, "crlf") == 0) *out = SERIALMON__EOL_CRLF;
    else if (strcmp(text, "cr") == 0) *out = SERIALMON__EOL_CR;
    else if (strcmp(text, "lf") == 0) *out = SERIALMON__EOL_LF;
    else if (strcmp(text, "none") == 0) *out = SERIALMON__EOL_NONE;
    else return false;
    return true;
}

/* "8N1", "7E1", "8N2": data bits, parity, stop bits. */
static bool serialmon__parse_framing(const char *text, bruce_usb_serial_config_t *line) {
    if (strlen(text) != 3 || text[0] < '5' || text[0] > '8' || (text[2] != '1' && text[2] != '2')) return false;
    switch (text[1]) {
        case 'N': case 'n': line->parity = BRUCE_USB_SERIAL_PARITY_NONE; break;
        case 'O': case 'o': line->parity = BRUCE_USB_SERIAL_PARITY_ODD; break;
        case 'E': case 'e': line->parity = BRUCE_USB_SERIAL_PARITY_EVEN; break;
        default: return false;
    }
    line->data_bits = (uint8_t)(text[0] - '0');
    line->stop_bits = (uint8_t)(text[2] - '0');
    return true;
}

int serialmon_app_main(int argc, char **argv) {
    ArgParser *root = ap_new_parser();
    if (root == NULL) return BRUCE_ERR_NO_MEMORY;
    ap_set_helptext(
        root,
        "Serial monitor for a USB-to-serial adapter (CH340, CP210x, FTDI, or a CDC-ACM board such as an "
        "Arduino, ESP32-S3 or Pico) plugged into the USB port in Host mode. `serialmon [baud]` shows what "
        "the target sends and sends what you type; Ctrl+] quits. Unplugging the adapter waits for it "
        "again."
    );
    ap_set_version(root, "serialmon (BruceOS) 1.0");
    ap_add_optional_arg(root, "baud", "Baud rate (default 115200)");
    ap_add_str_opt(root, "f", "8N1");
    ap_set_opt_help(root, "f", "Framing: data bits, parity (N, O, E) and stop bits, e.g. 8N1 or 7E1");
    ap_add_str_opt(root, "l", "crlf");
    ap_set_opt_help(root, "l", "What Enter sends: crlf (default), cr, lf or none");
    ap_add_flag(root, "e");
    ap_set_opt_help(root, "e", "Echo what you type (for targets that don't echo it back)");
    ap_add_flag(root, "r");
    ap_set_opt_help(root, "r", "Reset the target on connect by pulsing RTS and DTR (ESP32, Arduino)");

    if (!ap_parse(root, argc, argv)) {
        ap_status_t status = ap_get_status(root);
        if (status != AP_STATUS_HELP && status != AP_STATUS_VERSION) ap_print_help(root);
        int result = status == AP_STATUS_HELP || status == AP_STATUS_VERSION ? BRUCE_OK
                     : status == AP_STATUS_NO_MEMORY                         ? BRUCE_ERR_NO_MEMORY
                                                                             : BRUCE_ERR_INVALID_ARGUMENT;
        ap_free(root);
        return result;
    }
    if (!ap_has_args(root) && runtime__is_gui_requested()) {
        ap_free(root);
        return serialmon__gui();
    }

    serialmon__options_t opts = {.line = {.baud = 115200}, .eol = SERIALMON__EOL_CRLF};
    opts.echo = ap_found(root, "e");
    opts.reset = ap_found(root, "r");
    int result = BRUCE_OK;
    const char *baud = ap_get_arg(root, "baud");
    if (baud != NULL) {
        char *end = NULL;
        unsigned long value = strtoul(baud, &end, 10);
        if (*end != '\0' || value < 50 || value > 12000000) {
            stdio__printf("serialmon: invalid baud rate '%s'\n", baud);
            result = BRUCE_ERR_INVALID_ARGUMENT;
        }
        opts.line.baud = (uint32_t)value;
    }
    if (result == BRUCE_OK && !serialmon__parse_framing(ap_get_str_value(root, "f"), &opts.line)) {
        stdio__printf("serialmon: -f takes framing like 8N1 or 7E1\n");
        result = BRUCE_ERR_INVALID_ARGUMENT;
    }
    if (result == BRUCE_OK && !serialmon__parse_eol(ap_get_str_value(root, "l"), &opts.eol)) {
        stdio__printf("serialmon: -l takes crlf, cr, lf or none\n");
        result = BRUCE_ERR_INVALID_ARGUMENT;
    }
    ap_free(root);
    if (result != BRUCE_OK) return result;
    return serialmon__run(&opts);
}
