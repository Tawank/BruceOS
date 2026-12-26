#include "printers_app.h"

#include "ipp.h"

#include <stdio.h>
#include <string.h>

#include "core_sdk/dialog.h"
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

static void printers__discover(printers_screen_t *screen) {
    int id;
    bruce_result_t result = printers__interface(&id);
    if (result == BRUCE_ERR_CANCELLED) return;
    if (result != BRUCE_OK) {
        dialog__message(BRUCE_DIALOG_INFO, "Printers", "Connect to Wi-Fi or Ethernet first.");
        return;
    }

    screen->count = 0;
    int secure = netif__browse_services(id, "_ipps", "rp", screen->services, PRINTER_MAX);
    printers__add_services(screen, secure, true);
    int plain = netif__browse_services(id, "_ipp", "rp", screen->services, PRINTER_MAX);
    printers__add_services(screen, plain, false);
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
    if (!printers__supports_format(&status, format)) {
        dialog__message(BRUCE_DIALOG_ERROR, "Print", "The printer does not advertise support for this file format.");
        return;
    }
    const char *filename = strrchr(screen->path, '/');
    const bruce_dialog_choice_t confirm[] = {{.label = "Send print job"}, {.label = "Cancel"}};
    result = dialog__choice("Print", filename ? filename + 1 : screen->path, confirm, 2, &selected);
    if (result != BRUCE_OK || selected == 1) return;

    result = printers__print(uri, trust_pem, skip_verify, screen->path, format);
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

static void printers__open(const char *uri, printers_screen_t *screen) {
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
        printers__show_queue(uri, trust_pem, skip_verify, status, screen);
    } else {
        const char *message = "Could not read printer capabilities.";
        if (result == BRUCE_ERR_INVALID_ARGUMENT) message = "Enter an ipp:// or ipps:// queue URI.";
        if (certificate_error) message = "Certificate verification failed. Check the certificate, hostname, and clock.";
        dialog__message(BRUCE_DIALOG_ERROR, "Printer", message);
    }
    memory__free(trust_pem);
}

int printers_app_main(int argc, char **argv) {
    if (argc > 1 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0)) {
        stdio__printf("Usage: printers [PDF, JPEG, PNG, TXT, or GIF path]\n");
        return BRUCE_OK;
    }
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
            printers__open(screen->manual, screen);
        } else {
            printers__open(screen->entries[selected - FIRST_PRINTER].uri, screen);
        }
    }

    memory__free(screen);
    return BRUCE_OK;
}
