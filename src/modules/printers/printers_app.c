#include "printers_app.h"

#include "image_preview.h"
#include "ipp.h"
#include "page_jpeg.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core_sdk/dialog.h"
#include "core_sdk/input.h"
#include "core_sdk/runtime.h"
#include "core_sdk/memory.h"
#include "core_sdk/net.h"
#include "core_sdk/netif.h"
#include "core_sdk/stdio.h"
#include "core_sdk/storage.h"

#define PRINTER_MAX 8
#define PRINTER_URI_MAX 384

typedef struct {
    char name[64];
    char uri[PRINTER_URI_MAX];
    uint32_t ip;
} printer_entry_t;

typedef struct {
    printer_entry_t entries[2 * PRINTER_MAX];
    netif__service_t services[PRINTER_MAX];
    char manual[PRINTER_URI_MAX];
    char path[BRUCE_STORAGE_PATH_MAX];
    size_t count;
} printers_screen_t;

static bruce_result_t printers__interface(int *id) {
    netif__info_t interfaces[BRUCE_NETIF_MAX];
    bruce_dialog_choice_t choices[BRUCE_NETIF_MAX];
    int ids[BRUCE_NETIF_MAX];
    size_t count = 0;
    int total = netif__list(interfaces, BRUCE_NETIF_MAX);
    if (total < 0) return total;
    for (int i = 0; i < total; ++i) {
        const netif__info_t *link = &interfaces[i];
        if (!link->up || (link->kind != BRUCE_NETIF_WIFI_STATION && link->kind != BRUCE_NETIF_WIFI_AP &&
                          link->kind != BRUCE_NETIF_ETHERNET && link->kind != BRUCE_NETIF_USB_ETHERNET))
            continue;
        choices[count] = (bruce_dialog_choice_t){.label = link->name};
        ids[count++] = link->id;
    }
    if (!count) return BRUCE_ERR_NOT_FOUND;
    size_t selected = 0;
    if (count > 1) {
        bruce_result_t result = dialog__choice("Local network", NULL, choices, count, &selected);
        if (result != BRUCE_OK) return result;
    }
    *id = ids[selected];
    return BRUCE_OK;
}

static void printers__add_services(printers_screen_t *screen, int count, bool tls) {
    for (int i = 0; i < count; ++i) {
        const netif__service_t *service = &screen->services[i];
        if (!service->txt[0]) continue;
        char host[72];
        if (!tls && service->ip) {
            net__format_ipv4(service->ip, host, sizeof(host));
        } else {
            const char *suffix = strchr(service->hostname, '.') ? "" : ".local";
            snprintf(host, sizeof(host), "%s%s", service->hostname, suffix);
        }

        printer_entry_t *entry = &screen->entries[screen->count++];
        entry->ip = service->ip;
        snprintf(entry->name, sizeof(entry->name), "%s", service->name);
        snprintf(entry->uri, sizeof(entry->uri), "%s://%s:%u%s%s", tls ? "ipps" : "ipp", host,
                 (unsigned)service->port, service->txt[0] == '/' ? "" : "/", service->txt);
    }
}

static void printers__discover_on_link(printers_screen_t *screen, int id) {
    screen->count = 0;
    int secure = netif__browse_services(id, "_ipps", "rp", screen->services, PRINTER_MAX);
    printers__add_services(screen, secure, true);
    int plain = netif__browse_services(id, "_ipp", "rp", screen->services, PRINTER_MAX);
    printers__add_services(screen, plain, false);
}

static void printers__discover(printers_screen_t *screen) {
    int id;
    bruce_result_t result = printers__interface(&id);
    if (result == BRUCE_ERR_CANCELLED) return;
    if (result != BRUCE_OK) {
        dialog__message(BRUCE_DIALOG_INFO, "Printers", "Connect to Wi-Fi or Ethernet first.");
        return;
    }

    printers__discover_on_link(screen, id);
    if (!screen->count)
        dialog__message(BRUCE_DIALOG_INFO, "Printers",
                        "No IPP queues found. Enter the printer URI manually.");
}

static bruce_result_t printers__pick_certificate(char **out_pem) {
    enum { PEM_LIMIT = 8192 };
    char path[BRUCE_STORAGE_PATH_MAX];
    bruce_result_t result = dialog__pick_file("/", ".pem,.crt,.cer", path, sizeof(path),
                                             "Choose trusted PEM");
    if (result != BRUCE_OK) return result;

    bruce_file_id_t file;
    result = storage__open(path, BRUCE_STORAGE_OPEN_READ, &file);
    if (result != BRUCE_OK) return result;

    char *pem = memory__malloc(PEM_LIMIT + 2);
    if (!pem) {
        storage__close(file);
        return BRUCE_ERR_NO_MEMORY;
    }
    size_t size = 0;
    while (size <= PEM_LIMIT) {
        size_t read = 0;
        result = storage__read(file, pem + size, PEM_LIMIT + 1 - size, &read);
        if (result != BRUCE_OK || !read) break;
        size += read;
    }
    storage__close(file);
    pem[size] = '\0';
    if (result == BRUCE_OK && (size > PEM_LIMIT || memchr(pem, 0, size) ||
                               !strstr(pem, "-----BEGIN CERTIFICATE-----"))) {
        result = BRUCE_ERR_INVALID_ARGUMENT;
    }
    if (result == BRUCE_OK) *out_pem = pem;
    else memory__free(pem);
    return result;
}

typedef struct {
    const char *uri;
    const char *trust_pem;
    bool skip_verify;
    const printer_status_t *capabilities;
    unsigned sent;
} printers_text_job_t;

static bruce_result_t printers__send_text_page(const void *jpeg, size_t size, void *context) {
    printers_text_job_t *job = context;
    char progress[48];
    snprintf(progress, sizeof(progress), "Sending page %u...", job->sent + 1);
    (void)dialog__message_show(BRUCE_DIALOG_INFO, "Print text", progress);
    bruce_result_t result = printers__print_jpeg(job->uri, job->trust_pem, job->skip_verify, jpeg, size, job->capabilities);
    if (result == BRUCE_OK) ++job->sent;
    return result;
}

static void printers__show_queue(const char *uri, const char *trust_pem, bool skip_verify,
                                   printer_status_t status, printers_screen_t *screen) {
    const char *state = status.state == 3 ? "Idle" : status.state == 4 ? "Printing" :
                        status.state == 5 ? "Stopped" : "Unknown status";
    char formats[32];
    printers__format_summary(&status, formats, sizeof(formats));
    char summary[64];
    snprintf(summary, sizeof(summary), "%s | %s", state, formats);

    const bruce_dialog_choice_t actions[] = {{.label = "Print file"}, {.label = "Back"}};
    size_t selected = 0;
    bruce_result_t result = dialog__choice("Printer", summary, actions, 2, &selected);
    if (result != BRUCE_OK || selected == 1) return;
    if (!screen->path[0]) {
        result = dialog__pick_file("/", PRINTERS_EXTENSIONS, screen->path, sizeof(screen->path), "Print file");
        if (result != BRUCE_OK) return;
    }

    const char *format = printers__format(screen->path);
    bool image_layout = format && (strcmp(format, "image/jpeg") == 0 || strcmp(format, "image/png") == 0) &&
                        printers__supports_format(&status, "image/jpeg");
    bool text_layout = format && strcmp(format, "text/plain") == 0 &&
                       printers__supports_format(&status, "image/jpeg");
    if (!image_layout && !text_layout && !printers__supports_format(&status, format)) {
        dialog__message(BRUCE_DIALOG_ERROR, "Print", "The printer does not advertise support for this file format.");
        return;
    }
    unsigned scale = 100;
    unsigned text_scale = 2;
    if (text_layout) {
        result = printers__text_preview(screen->path, status.default_media, &text_scale);
        if (result == BRUCE_ERR_CANCELLED) return;
        if (result != BRUCE_OK) {
            dialog__message(BRUCE_DIALOG_ERROR, "Text preview", result__to_string(result));
            return;
        }
    }
    if (image_layout) {
        result = printers__image_preview(screen->path, status.default_media, &scale);
        if (result == BRUCE_ERR_CANCELLED) return;
        if (result != BRUCE_OK) {
            dialog__message(BRUCE_DIALOG_ERROR, "Image size", result__to_string(result));
            return;
        }
    }
    const char *filename = strrchr(screen->path, '/');
    const bruce_dialog_choice_t confirm[] = {
        {.label = text_layout ? "Send pages as JPEG jobs" : "Send print job"}, {.label = "Cancel"},
    };
    result = dialog__choice("Print", filename ? filename + 1 : screen->path, confirm, 2, &selected);
    if (result != BRUCE_OK || selected == 1) return;

    if (text_layout) {
        printers_text_job_t job = {
            .uri = uri, .trust_pem = trust_pem, .skip_verify = skip_verify, .capabilities = &status,
        };
        result = printers__text_jpeg(screen->path, status.default_media, text_scale, printers__send_text_page, &job);
        char message[128];
        if (result == BRUCE_OK) {
            snprintf(message, sizeof(message), "Printer accepted %u page(s).", job.sent);
        } else {
            snprintf(message, sizeof(message), "%u page(s) accepted. Check the printer before retrying. %s",
                     job.sent, result__to_string(result));
        }
        dialog__message(result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR, "Print text", message);
        return;
    }
    if (image_layout) {
        const void *jpeg = NULL;
        size_t size = 0;
        (void)dialog__message_show(BRUCE_DIALOG_INFO, "Print", "Preparing JPEG page...");
        result = printers__page_jpeg(screen->path, status.default_media, scale, &jpeg, &size);
        if (result != BRUCE_OK) {
            dialog__message(BRUCE_DIALOG_ERROR, "Could not prepare page", result__to_string(result));
            return;
        }
        result = printers__print_jpeg(uri, trust_pem, skip_verify, jpeg, size, &status);
        (void)memory__external_free(jpeg);
    } else {
        result = printers__print(uri, trust_pem, skip_verify, screen->path, format);
    }
    dialog__message(result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR, "Print",
                    result == BRUCE_OK ? "Printer accepted the job."
                                       : "Job acceptance could not be confirmed. Check the printer before retrying.");
}

static const char *printers__matching_ipps(const char *uri, const printers_screen_t *screen) {
    const printer_entry_t *plain = NULL;
    for (size_t i = 0; i < screen->count; ++i) {
        if (strcmp(uri, screen->entries[i].uri) == 0) {
            plain = &screen->entries[i];
            break;
        }
    }
    if (!plain || !plain->ip) return NULL;
    const char *path = strchr(plain->uri + 6, '/');
    if (!path) return NULL;
    for (size_t i = 0; i < screen->count; ++i) {
        const printer_entry_t *entry = &screen->entries[i];
        if (entry->ip != plain->ip || strncmp(entry->uri, "ipps://", 7) != 0 ||
            strcmp(entry->name, plain->name) != 0) continue;
        const char *secure_path = strchr(entry->uri + 7, '/');
        if (secure_path && strcmp(secure_path, path) == 0) return entry->uri;
    }
    return NULL;
}

static void printers__show_capabilities(const printer_status_t *status) {
    char formats[32];
    printers__format_summary(status, formats, sizeof(formats));
    const char *state = status->state == 3 ? "Idle" : status->state == 4 ? "Printing" :
                        status->state == 5 ? "Stopped" : "Unknown";
    char message[384];
    snprintf(message, sizeof(message),
             "State: %s\nBruceOS print formats: %s%s%s%s%s%s%s%s%s%s%s",
             state, formats,
             status->accepting_known ? "\nAccepting jobs: " : "",
             status->accepting_known ? (status->accepting ? "Yes" : "No") : "",
             status->color_known ? "\nColor: " : "",
             status->color_known ? (status->color ? "Yes" : "No") : "",
             status->duplex_known ? "\nDuplex: " : "",
             status->duplex_known ? (status->duplex ? "Yes" : "No") : "",
             status->model[0] ? "\nModel: " : "", status->model,
             status->default_media[0] ? "\nDefault paper: " : "", status->default_media);
    if (!runtime__is_gui_requested()) {
        dialog__message(BRUCE_DIALOG_INFO, "Printer capabilities", message);
        return;
    }
    bruce_viewer_id_t viewer;
    if (dialog__create_text_viewer("Printer capabilities", message, &viewer) != BRUCE_OK) return;
    (void)input__flush();
    bruce_input_event_t event;
    while (input__read(&event, UINT32_MAX) == BRUCE_OK) {
        if (event.action != BRUCE_INPUT_PRESS) continue;
        if (event.code == BRUCE_INPUT_CODE_BACK || event.code == BRUCE_INPUT_CODE_SELECT ||
            event.code == BRUCE_INPUT_CODE_BUTTON_A || event.code == BRUCE_INPUT_CODE_BUTTON_B) break;
        if (event.code == BRUCE_INPUT_CODE_UP || event.code == BRUCE_INPUT_CODE_PREV)
            (void)dialog__viewer_scroll(viewer, -1);
        if (event.code == BRUCE_INPUT_CODE_DOWN || event.code == BRUCE_INPUT_CODE_NEXT)
            (void)dialog__viewer_scroll(viewer, 1);
    }
    (void)dialog__viewer_close(viewer);
}

static void printers__open(const char *uri, printers_screen_t *screen, bool info_only) {
    printer_status_t status;
    bool certificate_error;
    char *trust_pem = NULL;
    bool skip_verify = false;
    bruce_result_t result = printers__query(uri, NULL, false, &status, &certificate_error);
    if (status.http_status == 426 && strncmp(uri, "ipp://", 6) == 0) {
        const char *secure_uri = printers__matching_ipps(uri, screen);
        if (!secure_uri) {
            dialog__message(BRUCE_DIALOG_INFO, "Printer requires TLS",
                            "This queue returned HTTP 426. Discover or enter its IPPS queue URI.");
            return;
        }
        const bruce_dialog_choice_t actions[] = {{.label = "Open IPPS queue"}, {.label = "Back"}};
        size_t selected = 0;
        result = dialog__choice("Printer requires TLS", NULL, actions, 2, &selected);
        if (result != BRUCE_OK || selected == 1) return;
        uri = secure_uri;
        result = printers__query(uri, NULL, false, &status, &certificate_error);
    }
    if (certificate_error) {
        enum { CONTINUE_UNVERIFIED, CHOOSE_PEM, BACK };
        const bruce_dialog_choice_t actions[] = {
            [CONTINUE_UNVERIFIED] = {.label = "Continue without verification"},
            [CHOOSE_PEM] = {.label = "Choose trusted PEM"},
            [BACK] = {.label = "Back"},
        };
        size_t selected = 0;
        result = dialog__choice("IPPS certificate", "Printer identity could not be verified",
                                actions, sizeof(actions) / sizeof(actions[0]), &selected);
        if (result != BRUCE_OK || selected == BACK) return;
        skip_verify = selected == CONTINUE_UNVERIFIED;
        if (selected == CHOOSE_PEM) {
            result = printers__pick_certificate(&trust_pem);
            if (result == BRUCE_ERR_CANCELLED) return;
            if (result != BRUCE_OK) {
                dialog__message(BRUCE_DIALOG_ERROR, "IPPS certificate", "Choose a readable PEM certificate up to 8 KB.");
                return;
            }
        }
        result = printers__query(uri, trust_pem, skip_verify, &status, &certificate_error);
    }

    if (result == BRUCE_OK) {
        if (info_only) {
            printers__show_capabilities(&status);
        } else {
            printers__show_queue(uri, trust_pem, skip_verify, status, screen);
        }
    } else {
        const char *message = "Could not read printer capabilities.";
        if (result == BRUCE_ERR_INVALID_ARGUMENT) message = "Enter an ipp:// or ipps:// queue URI.";
        if (certificate_error) message = "Certificate verification failed. Check the certificate, hostname, and clock.";
        dialog__message(BRUCE_DIALOG_ERROR, "Printer", message);
    }
    memory__free(trust_pem);
}

static bruce_result_t printers__device_info(const char *interface, const char *address) {
    uint32_t ip;
    if (net__parse_ipv4(address, &ip) != BRUCE_OK) return BRUCE_ERR_INVALID_ARGUMENT;
    char *end = NULL;
    long id = strtol(interface, &end, 10);
    if (!interface[0] || *end || id < 0 || id > INT_MAX) return BRUCE_ERR_INVALID_ARGUMENT;

    printers_screen_t *screen = memory__calloc(1, sizeof(*screen));
    if (!screen) return BRUCE_ERR_NO_MEMORY;
    printers__discover_on_link(screen, (int)id);

    bruce_dialog_choice_t choices[2 * PRINTER_MAX + 1];
    size_t index[2 * PRINTER_MAX];
    size_t count = 0;
    for (size_t i = 0; i < screen->count; ++i) {
        printer_entry_t *entry = &screen->entries[i];
        if (entry->ip != ip) continue;
        index[count] = i;
        choices[count++] = (bruce_dialog_choice_t){
            .label = entry->name,
            .right_text = strncmp(entry->uri, "ipps:", 5) == 0 ? "IPPS" : "IPP",
        };
    }
    if (!count) {
        dialog__message(BRUCE_DIALOG_INFO, "Printer capabilities", "No IPP queue found for this device.");
    } else {
        choices[count] = (bruce_dialog_choice_t){.label = "Back"};
        size_t selected = 0;
        if (count == 1 || (dialog__choice("Choose print queue", address, choices, count + 1, &selected) == BRUCE_OK &&
                           selected < count)) {
            printers__open(screen->entries[index[selected]].uri, screen, true);
        }
    }
    memory__free(screen);
    return BRUCE_OK;
}

int printers_app_main(int argc, char **argv) {
    if (argc > 1 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0)) {
        stdio__printf("Usage: printers [PDF, JPEG, PNG, TXT, or GIF path]\n");
        return BRUCE_OK;
    }
    if (argc == 4 && strcmp(argv[1], "--device-info") == 0) return printers__device_info(argv[2], argv[3]);
    if (argc > 2 || (argc == 2 && (!printers__format(argv[1]) || strlen(argv[1]) >= BRUCE_STORAGE_PATH_MAX)))
        return BRUCE_ERR_INVALID_ARGUMENT;

    printers_screen_t *screen = memory__calloc(1, sizeof(*screen));
    if (!screen) return BRUCE_ERR_NO_MEMORY;
    if (argc == 2) snprintf(screen->path, sizeof(screen->path), "%s", argv[1]);

    for (;;) {
        enum { DISCOVER, MANUAL, FIRST_PRINTER };
        bruce_dialog_choice_t choices[FIRST_PRINTER + 2 * PRINTER_MAX + 1] = {
            [DISCOVER] = {.label = "Discover printers"},
            [MANUAL] = {.label = "Enter printer URI"},
        };
        for (size_t i = 0; i < screen->count; ++i) {
            choices[FIRST_PRINTER + i].label = screen->entries[i].name;
            choices[FIRST_PRINTER + i].right_text = strncmp(screen->entries[i].uri, "ipps:", 5) == 0 ? "IPPS" : "IPP";
        }
        size_t back = FIRST_PRINTER + screen->count;
        choices[back] = (bruce_dialog_choice_t){.label = "Back"};
        size_t selected = 0;
        bruce_result_t result = dialog__choice("Printers", NULL, choices, back + 1, &selected);
        if (result != BRUCE_OK || selected == back) break;
        if (argc == 1) screen->path[0] = '\0';
        if (selected == DISCOVER) {
            printers__discover(screen);
        } else if (selected == MANUAL) {
            char uri[PRINTER_URI_MAX];
            result = dialog__text_input("Printer URI", "ipp://host:631/ipp/print",
                                        screen->manual, false, uri, sizeof(uri));
            if (result != BRUCE_OK) continue;
            snprintf(screen->manual, sizeof(screen->manual), "%s", uri);
            printers__open(screen->manual, screen, false);
        } else {
            printers__open(screen->entries[selected - FIRST_PRINTER].uri, screen, false);
        }
    }

    memory__free(screen);
    return BRUCE_OK;
}
