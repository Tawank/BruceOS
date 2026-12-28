#include "wifi_beacon.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "core_sdk/dialog.h"
#include "core_sdk/display.h"
#include "core_sdk/input.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"
#include "core_sdk/wifi.h"
#include "esp_random.h"

#include "wifi_app_common.h"

/* Most SSIDs one `wifi beacon` run advertises at once. */
#define WIFI_BEACON_MAX_SSIDS 32
/* Longest beacon frame wifi_beacon__build() produces: 24-byte 802.11 header +
 * 12 fixed fields + SSID element (2 + 32) + supported-rates (10) + DS-param
 * (3), rounded up. */
#define WIFI_BEACON_FRAME_MAX 96

/* 2.4 GHz channels the broadcast cycles through, so the fake networks turn up
 * for scanners parked on any of the common non-overlapping channels. */
static const uint8_t WIFI_BEACON_CHANNELS[] = {1, 6, 11};

/* Advertised when `wifi beacon` is run with no SSID arguments -- a generic
 * mix so the broadcast has something recognisable to show without the user
 * having to supply names. */
static const char *const WIFI_BEACON_DEFAULT_SSIDS[] = {
    "Free WiFi",     "Public WiFi", "Guest Network",  "Coffee Shop WiFi",
    "Airport Free",  "Hotel Guest", "Conference WiFi", "NETGEAR",
    "linksys",       "TP-Link",     "Home Network",    "Office WiFi",
    "AndroidAP",     "Hidden",      "default",         "Lobby",
};

typedef struct {
    const char *ssids[WIFI_BEACON_MAX_SSIDS];
    /* A stable, locally-administered random BSSID per SSID, so each shows up
     * as one consistent open access point in scanners. */
    uint8_t bssids[WIFI_BEACON_MAX_SSIDS][6];
    size_t count;
    size_t channel_index; /* Index into WIFI_BEACON_CHANNELS, advanced each round. */
} wifi_beacon_t;

/* Builds an open-ESS 802.11 beacon frame for `ssid` advertised from `bssid`
 * on `channel` into `out` (>= WIFI_BEACON_FRAME_MAX bytes) and returns its
 * length. Advertised as open because nothing is actually listening behind it;
 * wifi__tx_raw() sends it verbatim (the driver fills the sequence number). */
static size_t wifi_beacon__build(uint8_t *out, const char *ssid, const uint8_t bssid[6], uint8_t channel) {
    size_t ssid_len = strlen(ssid);
    if (ssid_len > BRUCE_WIFI_SSID_MAX_LEN) ssid_len = BRUCE_WIFI_SSID_MAX_LEN;
    uint8_t *p = out;
    *p++ = 0x80; /* type/subtype: management, beacon */
    *p++ = 0x00; /* frame control flags */
    *p++ = 0x00; /* duration */
    *p++ = 0x00;
    memset(p, 0xFF, 6); /* addr1: broadcast destination */
    p += 6;
    memcpy(p, bssid, 6); /* addr2: source */
    p += 6;
    memcpy(p, bssid, 6); /* addr3: BSSID */
    p += 6;
    *p++ = 0x00; /* sequence control (driver fills the real value) */
    *p++ = 0x00;
    memset(p, 0x00, 8); /* timestamp */
    p += 8;
    *p++ = 0x64; /* beacon interval: 100 TU */
    *p++ = 0x00;
    *p++ = 0x01; /* capability info: ESS, open */
    *p++ = 0x04;
    *p++ = 0x00; /* element: SSID */
    *p++ = (uint8_t)ssid_len;
    memcpy(p, ssid, ssid_len);
    p += ssid_len;
    *p++ = 0x01; /* element: supported rates */
    *p++ = 0x08;
    *p++ = 0x82;
    *p++ = 0x84;
    *p++ = 0x8b;
    *p++ = 0x96;
    *p++ = 0x24;
    *p++ = 0x30;
    *p++ = 0x48;
    *p++ = 0x6c;
    *p++ = 0x03; /* element: DS parameter set (current channel) */
    *p++ = 0x01;
    *p++ = channel;
    return (size_t)(p - out);
}

/* Transmits one beacon per SSID on the next channel in the hop sequence.
 * Returns the result of the last transmit so the caller can notice the radio
 * going away. */
static bruce_result_t wifi_beacon__round(wifi_beacon_t *beacon) {
    uint8_t channel = WIFI_BEACON_CHANNELS[beacon->channel_index % sizeof(WIFI_BEACON_CHANNELS)];
    beacon->channel_index++;
    uint8_t frame[WIFI_BEACON_FRAME_MAX];
    bruce_result_t result = BRUCE_OK;
    for (size_t i = 0; i < beacon->count; ++i) {
        size_t len = wifi_beacon__build(frame, beacon->ssids[i], beacon->bssids[i], channel);
        result = wifi__tx_raw(frame, len, channel);
    }
    return result;
}

static bruce_result_t wifi_beacon__poll(void *context, bool *out_complete) {
    (void)wifi_beacon__round((wifi_beacon_t *)context);
    *out_complete = false; /* Runs until the user stops it, never on its own. */
    return BRUCE_OK;
}

/* Shows a "broadcasting" window and transmits a round every interval from its
 * poll callback (on this app's task). Selecting Stop or pressing Back returns;
 * a lost-and-regained redraw re-shows it, as the scan picker does. */
static void wifi_beacon__gui(wifi_beacon_t *beacon) {
    char subtitle[48];
    snprintf(
        subtitle, sizeof(subtitle), "Broadcasting %u SSID%s", (unsigned)beacon->count,
        beacon->count == 1 ? "" : "s"
    );
    const bruce_dialog_choice_t choices[] = {
        {.label = "Stop", .value = "stop", .icon_name = "wifi-cancel"},
    };
    for (;;) {
        size_t selected = 0;
        bool complete = false;
        const bruce_dialog_options_t options = {
            .style = BRUCE_DIALOG_STYLE_WINDOW,
            .poll = wifi_beacon__poll,
            .poll_context = beacon,
            .poll_interval_ms = 100,
            .out_poll_complete = &complete,
        };
        bruce_result_t result = dialog__choice_ex("Beacon spam", subtitle, choices, 1, &selected, &options);
        if (result == BRUCE_ERR_CANCELLED && display__await_redraw()) {
            (void)input__flush();
            continue;
        }
        return; /* Stop selected, Back, or error. */
    }
}

/* Transmits a round, then waits up to 100 ms for a keypress; any key or
 * Ctrl-C (stdio__read returns BRUCE_ERR_CANCELLED) stops the broadcast. */
static void wifi_beacon__tty(wifi_beacon_t *beacon) {
    stdio__printf(
        "Broadcasting %u beacon SSID%s. Press any key or Ctrl-C to stop.\n",
        (unsigned)beacon->count,
        beacon->count == 1 ? "" : "s"
    );
    for (;;) {
        wifi_beacon__round(beacon);
        char byte;
        size_t got = 0;
        bruce_result_t result = stdio__read(&byte, 1, 100, &got);
        if (result == BRUCE_ERR_CANCELLED) break;
        if (result == BRUCE_OK && got > 0) break;
        /* BRUCE_ERR_TIMEOUT: nothing pressed, keep broadcasting. */
    }
}

int wifi_beacon__run(ArgParser *parser) {
    wifi_beacon_t beacon = {0};
    int provided = ap_count_args(parser);
    if (provided > 0) {
        for (int i = 0; i < provided && beacon.count < WIFI_BEACON_MAX_SSIDS; ++i) {
            const char *ssid = ap_get_arg_at_index(parser, i);
            if (ssid != NULL && ssid[0] != '\0') beacon.ssids[beacon.count++] = ssid;
        }
    } else {
        size_t defaults = sizeof(WIFI_BEACON_DEFAULT_SSIDS) / sizeof(WIFI_BEACON_DEFAULT_SSIDS[0]);
        for (size_t i = 0; i < defaults && beacon.count < WIFI_BEACON_MAX_SSIDS; ++i) {
            beacon.ssids[beacon.count++] = WIFI_BEACON_DEFAULT_SSIDS[i];
        }
    }
    if (beacon.count == 0) {
        stdio__printf("wifi beacon: no usable SSID given\n");
        return -1;
    }
    for (size_t i = 0; i < beacon.count; ++i) {
        uint32_t a = esp_random();
        uint32_t b = esp_random();
        /* Locally administered (bit 1 set), unicast (bit 0 clear). */
        beacon.bssids[i][0] = (uint8_t)((a & 0xFCu) | 0x02u);
        beacon.bssids[i][1] = (uint8_t)(a >> 8);
        beacon.bssids[i][2] = (uint8_t)(a >> 16);
        beacon.bssids[i][3] = (uint8_t)(a >> 24);
        beacon.bssids[i][4] = (uint8_t)b;
        beacon.bssids[i][5] = (uint8_t)(b >> 8);
    }

    /* Send the first beacon up front so a radio that can't transmit is
     * reported now, rather than silently looping over failed rounds. */
    uint8_t frame[WIFI_BEACON_FRAME_MAX];
    uint8_t channel = WIFI_BEACON_CHANNELS[0];
    size_t len = wifi_beacon__build(frame, beacon.ssids[0], beacon.bssids[0], channel);
    bruce_result_t first = wifi__tx_raw(frame, len, channel);
    if (first != BRUCE_OK) {
        wifi_app__notify("wifi-cancel", "Beacon spam failed", wifi_app__result_label(first), 4000);
        return -1;
    }
    wifi_app__notify("access-point", "Beacon spam", "Broadcasting...", 2000);

    if (runtime__is_gui_requested()) wifi_beacon__gui(&beacon);
    else wifi_beacon__tty(&beacon);

    wifi_app__notify("wifi-cancel", "Beacon spam stopped", NULL, 2000);
    return 0;
}
