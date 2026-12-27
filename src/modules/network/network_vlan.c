#include "network_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "core_sdk/dialog.h"
#include "core_sdk/memory.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"

static bruce_result_t network_app__vlan_refresh(void *context, bool *complete) {
    const uint64_t *deadline = context;
    *complete = runtime__now() >= *deadline;
    return BRUCE_OK;
}

static bruce_result_t network_app__vlan_gui(const netif__info_t *port, netif__vlan_counters_t *counters) {
    enum { PAGE_SIZE = 12 };
    size_t page = 0, selected = 0;
    char message[BRUCE_NETIF_NAME_MAX + 3];
    snprintf(message, sizeof(message), "%s RX", port->name);
    for (;;) {
        bruce_dialog_choice_t choices[PAGE_SIZE + 5] = {
            {.label = "Tagged frames"},
            {.label = "Untagged frames"},
        };
        char labels[PAGE_SIZE][24], counts[PAGE_SIZE][11];
        char tagged[21], untagged[11];
        size_t distinct = 0, shown = 0;
        uint64_t tagged_total = 0;
        for (unsigned vid = 0; vid < BRUCE_NETIF_VLAN_ID_COUNT; ++vid) {
            uint32_t frames = counters->tagged[vid];
            if (frames == 0) continue;
            tagged_total += frames;
            size_t index = distinct++;
            if (index < page * PAGE_SIZE || shown == PAGE_SIZE) continue;
            if (vid == 0) snprintf(labels[shown], sizeof(labels[shown]), "VID 0 (priority)");
            else snprintf(labels[shown], sizeof(labels[shown]), "VLAN %u", vid);
            snprintf(counts[shown], sizeof(counts[shown]), "%" PRIu32, frames);
            choices[shown + 2] = (bruce_dialog_choice_t){.label = labels[shown], .right_text = counts[shown]};
            ++shown;
        }
        snprintf(tagged, sizeof(tagged), "%" PRIu64, tagged_total);
        snprintf(untagged, sizeof(untagged), "%" PRIu32, counters->untagged);
        choices[0].right_text = tagged;
        choices[1].right_text = untagged;

        size_t count = shown + 2;
        size_t previous = SIZE_MAX, next = SIZE_MAX;
        if (page != 0) {
            previous = count;
            choices[count++] = (bruce_dialog_choice_t){.label = "Previous page"};
        }
        if (distinct > (page + 1) * PAGE_SIZE) {
            next = count;
            choices[count++] = (bruce_dialog_choice_t){.label = "Next page"};
        }
        const size_t back = count;
        choices[count++] = (bruce_dialog_choice_t){.label = "Back"};

        uint64_t deadline = runtime__now() + NETWORK_APP__REFRESH_MS;
        bool refreshed = false;
        const bruce_dialog_options_t options = {
            .style = BRUCE_DIALOG_STYLE_WINDOW,
            .poll = network_app__vlan_refresh,
            .poll_context = &deadline,
            .poll_interval_ms = NETWORK_APP__REFRESH_MS,
            .out_poll_complete = &refreshed,
            .keep_input = true,
        };
        if (selected >= count) selected = back;
        bruce_result_t result = dialog__choice_ex("VLAN Monitor", message, choices, count,
                                                  &selected, &options);
        if (result == BRUCE_ERR_CANCELLED) return BRUCE_OK;
        if (result != BRUCE_OK) return result;
        if (!refreshed) {
            if (selected == back) return BRUCE_OK;
            if (selected == previous) {
                --page;
                selected = 2;
            } else if (selected == next) {
                ++page;
                selected = 2;
            }
        }

        result = netif__vlan_counters(port->id, counters);
        if (result != BRUCE_OK) return result;
    }
}

bruce_result_t network_app__vlan(bool gui, const char *name) {
    netif__info_t ports[BRUCE_NETIF_MAX];
    int count = netif__list(ports, BRUCE_NETIF_MAX);
    bruce_dialog_choice_t choices[BRUCE_NETIF_MAX + 1];
    size_t indices[BRUCE_NETIF_MAX];
    size_t available = 0, selected = 0;
    for (int i = 0; i < count; ++i) {
        if (!network_app__wired(ports[i].kind) || (name != NULL && strcmp(name, ports[i].name) != 0)) continue;
        if (ports[i].kind == BRUCE_NETIF_ETHERNET) selected = available;
        indices[available] = i;
        choices[available++] = (bruce_dialog_choice_t){
            .label = network_app__kind_label(ports[i].kind), .right_text = ports[i].name,
            .icon_name = "ethernet",
        };
    }

    if (available == 0) {
        const char *message = "Ethernet port unavailable";
        if (gui) dialog__message(BRUCE_DIALOG_ERROR, "VLAN Monitor", message);
        else stdio__printf("%s\n", message);
        return BRUCE_ERR_NOT_FOUND;
    }
    if (gui && available > 1) {
        choices[available] = (bruce_dialog_choice_t){.label = "Back"};
        bruce_result_t result = dialog__choice_ex("VLAN Monitor", "Select Ethernet port", choices,
                                                  available + 1, &selected, BRUCE_DIALOG_WINDOW);
        if (result == BRUCE_ERR_CANCELLED || (result == BRUCE_OK && selected == available)) return BRUCE_OK;
        if (result != BRUCE_OK) return result;
    }

    const netif__info_t *port = &ports[indices[selected]];
    netif__vlan_counters_t *counters = (netif__vlan_counters_t *)memory__external_malloc_writable(sizeof(*counters));
    if (counters == NULL) return BRUCE_ERR_NO_MEMORY;

    bruce_result_t result = netif__vlan_counters(port->id, counters);
    if (result == BRUCE_OK && gui) {
        result = network_app__vlan_gui(port, counters);
    } else if (result == BRUCE_OK) {
        uint64_t tagged = 0;
        for (unsigned vid = 0; vid < BRUCE_NETIF_VLAN_ID_COUNT; ++vid)
            tagged += counters->tagged[vid];
        stdio__printf("%s RX since boot\nTagged: %" PRIu64 "\nUntagged: %" PRIu32 "\n",
                      port->name, tagged, counters->untagged);
        for (unsigned vid = 0; vid < BRUCE_NETIF_VLAN_ID_COUNT; ++vid) {
            if (counters->tagged[vid] != 0)
                stdio__printf("VID %u: %" PRIu32 "\n", vid, counters->tagged[vid]);
        }
    }
    (void)memory__external_free(counters);
    if (result == BRUCE_ERR_NOT_FOUND || result == BRUCE_ERR_UNSUPPORTED) {
        const char *message = "Ethernet port unavailable";
        if (gui) dialog__message(BRUCE_DIALOG_ERROR, "VLAN Monitor", message);
        else stdio__printf("%s\n", message);
    }
    return result;
}
