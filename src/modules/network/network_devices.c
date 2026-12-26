#include "network_devices.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core_sdk/app_runner.h"

#include "core_sdk/dialog.h"
#include "core_sdk/input.h"
#include "core_sdk/net.h"
#include "core_sdk/netif.h"
#include "core_sdk/process.h"
#include "core_sdk/runtime.h"
#include "core_sdk/tcp.h"

#define NETWORK_DEVICES_MAX 256
#define NETWORK_DEVICES_LABEL_MAX (BRUCE_NET_IPV4_TEXT_MAX + 2 + BRUCE_NETIF_HOSTNAME_MAX)

typedef struct {
    netif__discovery_t scan;
    size_t count;
    bool scan_finished;
    netif__neighbor_t neighbors[NETWORK_DEVICES_MAX];
    uint32_t services[NETWORK_DEVICES_MAX];
    netif__neighbor_details_t *details;
    char (*labels)[NETWORK_DEVICES_LABEL_MAX];
    bruce_dialog_choice_t choices[NETWORK_DEVICES_MAX + 2];
} network_devices__screen_t;

static bruce_result_t network_devices__interface(int *id, char *name, size_t capacity) {
    netif__info_t interfaces[BRUCE_NETIF_MAX];
    bruce_dialog_choice_t choices[BRUCE_NETIF_MAX];
    size_t indices[BRUCE_NETIF_MAX];
    size_t count = 0;
    int total = netif__list(interfaces, BRUCE_NETIF_MAX);
    for (int i = 0; i < total; ++i) {
        const netif__info_t *info = &interfaces[i];
        if (!info->up || (info->kind != BRUCE_NETIF_WIFI_STATION && info->kind != BRUCE_NETIF_WIFI_AP &&
                          info->kind != BRUCE_NETIF_ETHERNET && info->kind != BRUCE_NETIF_USB_ETHERNET))
            continue;
        indices[count] = i;
        choices[count++] = (bruce_dialog_choice_t){.label = info->name};
    }
    if (count == 0) {
        dialog__message(BRUCE_DIALOG_INFO, "Network devices", "Connect to Wi-Fi or Ethernet first.");
        return BRUCE_ERR_CANCELLED;
    }
    size_t selected = 0;
    if (count > 1) {
        bruce_result_t result = dialog__choice_ex(
            "Local network", "Choose a connection", choices, count, &selected, BRUCE_DIALOG_WINDOW
        );
        if (result != BRUCE_OK) return result;
    }
    const netif__info_t *info = &interfaces[indices[selected]];
    *id = info->id;
    snprintf(name, capacity, "%s", info->name);
    return BRUCE_OK;
}

static void network_devices__label(network_devices__screen_t *screen, size_t row, const char *suffix) {
    char address[BRUCE_NET_IPV4_TEXT_MAX];
    net__format_ipv4(screen->neighbors[row].ip, address, sizeof(address));
    snprintf(screen->labels[row], sizeof(screen->labels[row]), "%s%s%s",
             address, suffix ? "  " : "", suffix ? suffix : "");
}

static bruce_result_t network_devices__poll(void *context, bool *redraw) {
    network_devices__screen_t *screen = context;
    netif__neighbor_t batch[BRUCE_NETIF_DISCOVERY_BATCH];
    int count = netif__discover_poll(&screen->scan, batch, &screen->scan_finished);
    if (count < 0) return count;
    for (int i = 0; i < count && screen->count < NETWORK_DEVICES_MAX; ++i) {
        size_t row = screen->count++;
        screen->neighbors[row] = batch[i];
        network_devices__label(screen, row, netif__mac_vendor(batch[i].mac));
        screen->choices[row] = (bruce_dialog_choice_t){.label = screen->labels[row]};
    }
    *redraw = count > 0 || screen->scan_finished;
    return BRUCE_OK;
}

static void network_devices__name_batch(network_devices__screen_t *screen, size_t first) {
    size_t count = screen->count - first;
    if (!count) return;
    netif__neighbor_details_t names[BRUCE_NETIF_DISCOVERY_BATCH];
    if (netif__lookup_neighbor_names(screen->scan.id, screen->neighbors + first, count, names) != BRUCE_OK) return;
    for (size_t i = 0; i < count; ++i) {
        if (!names[i].hostname[0]) continue;
        network_devices__label(screen, first + i, names[i].hostname);
    }
}

static bruce_result_t network_devices__scan_choice(
    const char *title, const char *name, network_devices__screen_t *screen, size_t *selected
) {
    if (!runtime__is_gui_requested()) {
        while (!screen->scan_finished) {
            bool redraw;
            bruce_result_t result = network_devices__poll(screen, &redraw);
            if (result != BRUCE_OK || screen->scan_finished) return result;
            result = runtime__sleep(150);
            if (result != BRUCE_OK) return result;
        }
        return BRUCE_OK;
    }

    bool keep_input = false;
    while (!screen->scan_finished) {
        char summary[48];
        snprintf(summary, sizeof(summary), "%s: scanning (%u found)", name, (unsigned)screen->count);
        size_t shown = screen->count;
        screen->choices[shown] = (bruce_dialog_choice_t){.label = "Back"};
        bool redraw = false;
        const bruce_dialog_options_t options = {
            .style = BRUCE_DIALOG_STYLE_WINDOW,
            .poll = network_devices__poll,
            .poll_context = screen,
            .poll_interval_ms = 25,
            .out_poll_complete = &redraw,
            .keep_input = keep_input,
        };
        bruce_result_t result = dialog__choice_ex(title, summary, screen->choices, shown + 1, selected, &options);
        if (result != BRUCE_OK) return result;
        if (!redraw) return *selected < shown ? BRUCE_OK : BRUCE_ERR_CANCELLED;
        network_devices__name_batch(screen, shown);
        keep_input = true;
    }
    return BRUCE_OK;
}

static const char *network_devices__type_label(netif__device_type_t type) {
    switch (type) {
        case BRUCE_NETIF_DEVICE_PRINTER: return "Printer";
        case BRUCE_NETIF_DEVICE_SCANNER: return "Scanner";
        case BRUCE_NETIF_DEVICE_MEDIA_PLAYER: return "Media player";
        case BRUCE_NETIF_DEVICE_FILE_SERVER: return "File server";
        default: return NULL;
    }
}

static void network_devices__printer_formats(int id, uint32_t ip, char *out, size_t capacity) {
    const struct {
        const char *service;
        const char *label;
    } protocols[] = {{"_ipps", "IPPS"}, {"_ipp", "IPP"}};
    enum { SERVICE_LIMIT = 24 };
    netif__service_t *services = calloc(SERVICE_LIMIT, sizeof(*services));
    if (!services) {
        snprintf(out, capacity, "\nPrint formats unavailable");
        return;
    }

    size_t used = 0;
    for (size_t i = 0; i < sizeof(protocols) / sizeof(protocols[0]); ++i) {
        int count = netif__browse_services(id, protocols[i].service, "pdl", services, SERVICE_LIMIT);
        for (int j = 0; j < count; ++j) {
            const netif__service_t *service = &services[j];
            if (service->ip != ip || !service->txt[0]) continue;
            int written = snprintf(out + used, capacity - used, "\n%s: %s", protocols[i].label, service->txt);
            if (written < 0 || (size_t)written >= capacity - used) goto done;
            used += (size_t)written;
            break;
        }
    }
    if (!used) snprintf(out, capacity, "\nNo print formats advertised");
done:
    free(services);
}

static void network_devices__show_services(uint32_t services, char *out, size_t capacity) {
    size_t used = 0;
    for (unsigned i = 0; services && i < 32; ++i, services >>= 1) {
        if (!(services & 1u)) continue;
        const char *name = netif__neighbor_service_name(i);
        if (!name) continue;
        int written = snprintf(out + used, capacity - used, "%s%s", used ? ", " : "\nServices: ", name);
        if (written < 0 || (size_t)written >= capacity - used) break;
        used += (size_t)written;
    }
}

static void network_devices__show_open_ports(const char *address, char *out, size_t capacity) {
    static const uint16_t ports[] = {21, 22, 80, 443};
    bool open_ports[sizeof(ports) / sizeof(ports[0])] = {false};
    bool checked = false;
    for (size_t i = 0; i < sizeof(ports) / sizeof(ports[0]); ++i) {
        bruce_tcp_id_t socket;
        bruce_result_t result = tcp__connect(address, ports[i], 250, &socket);
        if (result == BRUCE_OK) {
            open_ports[i] = true;
            (void)tcp__close(socket);
        }
        checked |= result == BRUCE_OK || result == BRUCE_ERR_TIMEOUT || result == BRUCE_ERR_IO;
    }

    size_t used = 0;
    for (size_t i = 0; i < sizeof(ports) / sizeof(ports[0]); ++i) {
        if (!open_ports[i]) continue;
        int written = snprintf(out + used, capacity - used, "%s%u", used ? ", " : "\nOpen TCP ports: ",
                               (unsigned)ports[i]);
        if (written < 0 || (size_t)written >= capacity - used) return;
        used += (size_t)written;
    }
    if (!used) snprintf(out, capacity, "%s", checked ? "\nNo open TCP ports found (21, 22, 80, 443)"
                                                    : "\nTCP port check unavailable");
}

static void network_devices__show_detail(const char *title, const char *text) {
    bruce_viewer_id_t viewer;
    if (!runtime__is_gui_requested() ||
        dialog__create_text_viewer(title, text, &viewer) != BRUCE_OK) {
        dialog__message(BRUCE_DIALOG_INFO, title, text);
        return;
    }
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

static void network_devices__printer_info(int id, const char *address) {
    char args[48];
    snprintf(args, sizeof(args), "--device-info %d %s", id, address);
    const bruce_environment_variable_t gui = {.name = "GUI", .value = "1"};
    bool use_gui = runtime__is_gui_requested();
    int process = app_runner__run_with_environment(
        "printers", args, BRUCE_LAUNCH_FOREGROUND, use_gui ? &gui : NULL, use_gui ? 1u : 0u
    );
    bruce_result_t result = process > 0 ? process__wait(process, UINT32_MAX) : process;
    if (result != BRUCE_OK && result != BRUCE_ERR_CANCELLED)
        dialog__message(BRUCE_DIALOG_ERROR, "Printer capabilities", result__to_string(result));
}

static bruce_result_t network_devices__open(char *host, size_t capacity) {
    int id;
    char name[BRUCE_NETIF_NAME_MAX];
    bruce_result_t result = network_devices__interface(&id, name, sizeof(name));
    if (result != BRUCE_OK) return result;
    network_devices__screen_t *screen = calloc(1, sizeof(*screen));
    if (screen == NULL) return BRUCE_ERR_NO_MEMORY;

    screen->labels = calloc(NETWORK_DEVICES_MAX, sizeof(*screen->labels));
    if (!screen->labels) {
        free(screen);
        return BRUCE_ERR_NO_MEMORY;
    }

    const char *title = host ? "Choose a device" : "Network devices";
    bool refresh = true;
    size_t selected = 0;
    for (;;) {
        if (refresh) {
            result = netif__discover_start(id, &screen->scan);
            if (result != BRUCE_OK) break;
            screen->count = 0;
            screen->scan_finished = false;
            free(screen->details);
            screen->details = NULL;
            selected = 0;
            refresh = false;
        }

        if (!screen->scan_finished) {
            result = network_devices__scan_choice(title, name, screen, &selected);
            if (result != BRUCE_OK) break;
        }
        if (screen->scan_finished) {
            if (!screen->details && screen->count) {
                screen->details = calloc(screen->count, sizeof(*screen->details));
                if (!screen->details) {
                    result = BRUCE_ERR_NO_MEMORY;
                    break;
                }
                (void)netif__describe_neighbor_services(
                    id, screen->neighbors, screen->count, screen->details, screen->services
                );
                for (size_t i = 0; i < screen->count; ++i) {
                    const netif__neighbor_details_t *details = &screen->details[i];
                    const char *type = network_devices__type_label(details->type);
                    const char *vendor = netif__mac_vendor(screen->neighbors[i].mac);
                    const char *suffix = details->hostname[0] ? details->hostname : vendor != NULL ? vendor : type;
                    network_devices__label(screen, i, suffix);
                    screen->choices[i].right_text = suffix != type ? type : NULL;
                }
            }

            screen->choices[screen->count] = (bruce_dialog_choice_t){.label = "Rescan"};
            screen->choices[screen->count + 1] = (bruce_dialog_choice_t){.label = "Back"};
            char summary[32];
            snprintf(summary, sizeof(summary), "%s: %u found", name, (unsigned)screen->count);
            result = dialog__choice_ex(title, summary, screen->choices, screen->count + 2, &selected, BRUCE_DIALOG_WINDOW);
            if (result != BRUCE_OK) break;
            refresh = selected == screen->count;
            if (refresh) continue;
            if (selected == screen->count + 1) {
                result = BRUCE_ERR_CANCELLED;
                break;
            }
        }
        if (host != NULL) {
            net__format_ipv4(screen->neighbors[selected].ip, host, capacity);
            break;
        }

        const uint8_t *mac = screen->neighbors[selected].mac;
        char address[BRUCE_NET_IPV4_TEXT_MAX];
        net__format_ipv4(screen->neighbors[selected].ip, address, sizeof(address));
        netif__neighbor_details_t current = {0};
        uint32_t services = 0;
        const netif__neighbor_details_t *details = &current;
        if (screen->details) {
            details = &screen->details[selected];
            services = screen->services[selected];
        } else {
            (void)netif__describe_neighbor_services(id, &screen->neighbors[selected], 1, &current, &services);
        }
        const char *type = network_devices__type_label(details->type);
        const char *vendor = netif__mac_vendor(mac);
        bool printer = details->type == BRUCE_NETIF_DEVICE_PRINTER;
        if (printer) {
            const bruce_dialog_choice_t actions[] = {
                {.label = "Device information"}, {.label = "Printer capabilities"}, {.label = "Back"},
            };
            size_t action = 0;
            if (dialog__choice_ex(address, details->hostname, actions, 3, &action, BRUCE_DIALOG_WINDOW) != BRUCE_OK ||
                action == 2) continue;
            if (action == 1) {
                network_devices__printer_info(id, address);
                continue;
            }
        }

        enum { DETAIL_SIZE = 832 };
        char *detail = calloc(1, DETAIL_SIZE);
        if (!detail) {
            result = BRUCE_ERR_NO_MEMORY;
            break;
        }
        snprintf(detail, DETAIL_SIZE, "%s%s%s%s%s%s%s  %02X:%02X:%02X:%02X:%02X:%02X",
                 details->hostname, details->hostname[0] ? "\n" : "",
                 type ? type : "", type ? "\n" : "", vendor ? vendor : "", vendor ? "\n" : "",
                 name, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        size_t used = strlen(detail);
        network_devices__show_services(services, detail + used, DETAIL_SIZE - used);
        used = strlen(detail);
        network_devices__show_open_ports(address, detail + used, DETAIL_SIZE - used);
        if (printer) {
            used = strlen(detail);
            snprintf(detail + used, DETAIL_SIZE - used, "\nAdvertised print formats");
            used = strlen(detail);
            network_devices__printer_formats(id, screen->neighbors[selected].ip, detail + used, DETAIL_SIZE - used);
        }
        network_devices__show_detail(address, detail);
        free(detail);
    }
    if (result != BRUCE_OK && result != BRUCE_ERR_CANCELLED)
        dialog__message(BRUCE_DIALOG_ERROR, title, result__to_string(result));
    free(screen->details);
    free(screen->labels);
    free(screen);
    return result;
}

bruce_result_t network_devices__pick(char *host, size_t capacity) {
    if (host == NULL || capacity < BRUCE_NET_IPV4_TEXT_MAX) return BRUCE_ERR_INVALID_ARGUMENT;
    return network_devices__open(host, capacity);
}

bruce_result_t network_devices__show(void) {
    bruce_result_t result = network_devices__open(NULL, 0);
    return result == BRUCE_ERR_CANCELLED ? BRUCE_OK : result;
}
