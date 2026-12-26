#include "esp_log.h"
#include "esp_log_level.h"
#include "esp_system.h"
#include <stdio.h>

#include "core_sdk/app_runner.h"
#include "core_sdk/ext_mem_loader.h"

#include "core/autostart/autostart.h"
#include "core/cellular/cellular.h"
#include "core/config/config.h"
#include "core/device/device.h"
#include "core/led/led.h"
#include "core/external_modules/external_modules.h"
#include "core/disk/disk.h"
#include "core/display/display.h"
#include "core/event_loop/event_loop.h"
#include "core/network/ethernet.h"
#include "core/process/process.h"
#include "core/stdio/stdio.h"
#include "core/storage/storage.h"
#include "core/usb/usb_internal.h"
#include "hal/hal.h"

#include "modules/apps/apps_app.h"
#include "modules/archive/archive_app.h"
#include "modules/bluetooth/bluetooth_app.h"
#include "modules/bluetooth_hid_host/bluetooth_hid_host_app.h"
#include "modules/bnu/bnu_app.h"
#include "modules/bootanimation/bootanimation_app.h"
#include "modules/bparted/bparted_app.h"
#include "modules/browser/browser_app.h"
#include "modules/bruce_launcher/bruce_launcher_app.h"
#include "modules/clock/clock_app.h"
#include "modules/config/config_app.h"
#include "modules/extmod/extmod_app.h"
#include "modules/device_bus/device_bus_app.h"
#include "modules/ffplay/ffplay_app.h"
#include "modules/filemanager/filemanager_app.h"
#include "modules/input/input_app.h"
#include "modules/ir/ir_app.h"
#include "modules/loaders/elf/elf_loader_app.h"
#include "modules/loaders/image/image_loader_app.h"
#include "modules/loaders/js/js_loader_app.h"
#if CONFIG_BRUCE_WASM_BUILTIN
#include "modules/loaders/wasm/wasm_loader_app.h"
#endif
#include "modules/nc/nc_app.h"
#include "modules/nmap/nmap_app.h"
#include "modules/notification_service/notification_service.h"
#include "modules/gps/gps_app.h"
#include "modules/serialmon/serialmon_app.h"
#include "modules/signalmon/signalmon_app.h"
#include "modules/nrf24/nrf24_app.h"
#include "modules/rf/rf_app.h"
#include "modules/remote/remote_app.h"
#include "modules/input_bridge/input_bridge_app.h"
#include "modules/player/player_app.h"
#include "modules/recorder/recorder_app.h"
#include "modules/privileged/app_settings/app_settings_app.h"
#if CONFIG_BRUCE_QEMU_TEST_MODE
#include "modules/selftest/selftest.h"
#endif
#include "modules/shell/shell_app.h"
#include "modules/ssh/ssh_app.h"
#include "modules/ssh/ssh_sftp_app.h"
#include "modules/system_menu/system_menu_app.h"
#include "modules/text/text_app.h"
#include "modules/utils/launcher/launcher_app.h"
#include "modules/utils/man/man_app.h"
#include "modules/utils/notify/notify_app.h"
#include "modules/utils/process/process_app.h"
#include "modules/utils/serial_commands/serial_commands_app.h"
#include "modules/utils/storage_commands/storage_commands_app.h"
#include "modules/utils/terminal/terminal_app.h"
#include "modules/webui/webui_app.h"
#include "modules/hal/hal_app.h"
#include "modules/printers/printers_app.h"
#include "modules/speedtest/speedtest_app.h"
#include "modules/network/network_app.h"
#include "modules/wifi/wifi_app.h"

// clang-format off
static const bruce_app_descriptor_t s_default_apps[] = {
    /* System - boot, launcher, config, diagnostics, power. */
    {"apps",                 "Browse installed apps",                                     "System",  apps_app_main,                0,     true },
    {"bootanimation",        "Play the boot animation",                                   "System",  bootanimation_app_main,       0,     false},
    {"bruce_launcher",       "Open the Bruce launcher",                                   "System",  bruce_launcher_app_main,      0,     true },
    {"clock",                "Show clock and timer tools",                                "System",  clock_app_main,               6144,  true },
    {"config",               "Configure Bruce settings",                                  "System",  config_app_main,              8192,  false},
    {"coredump",             "Show or export the last crash's core dump",                 "System",  bnu_coredump_app_main,        8192,  false},
    {"date",                 "Show or set the date and time",                             "System",  bnu_date_app_main,            0,     false},
    {"free",                 "Show memory usage",                                         "System",  bnu_free_app_main,            0,     false},
    {"refresh",              "Fully redraw an e-paper screen",                            "System",  bnu_refresh_app_main,         0,     false},
    {"memorydump",           "Dump a validated memory range",                             "System",  bnu_memorydump_app_main,      0,     false},
    {"launcher",             "Launches configured launcher",                              "System",  launcher_app_main,            3072,  false},
    {"man",                  "List commands or show command manuals",                     "System",  man_app_main,                 0,     false},
    {"menu",                 "Open the system menu",                                      "System",  system_menu_app_main,         0,     false},
    {"notification_service", "The notification service",                                  "System",  notification_service_main,    3072,  false},
    {"notify",               "Send a notification",                                       "System",  notify_app_main,              0,     false},
    {"appsettings",          "Manage app permissions and app data",                       "System",  app_settings_app_main,        8192,  false},
    {"permissions",          "Alias of appsettings",                                      "System",  app_settings_app_main,        8192,  false},
    {"process",              "List and manage processes",                                 "System",  process_app_main,             0,     false},
    {"reboot",               "Restart the device",                                        "System",  bnu_reboot_app_main,          0,     false},
#if CONFIG_BRUCE_QEMU_TEST_MODE
    {"selftest",             "Hardware and Core self-tests",                              "System",  selftest_app_main,            8192,  false},
#endif
    {"shutdown",             "Power off the device",                                      "System",  bnu_shutdown_app_main,        0,     false},
    {"sleep",                "Pause for a duration",                                      "System",  bnu_sleep_app_main,           0,     false},
    {"suspend",              "Sleep the device until Select is pressed",                  "System",  bnu_suspend_app_main,         0,     false},
    {"tone",                 "Play a square-wave audio tone",                             "System",  bnu_tone_app_main,            0,     false},
    {"ffplay",               "Minimal ffplay stand-in (plays local .wav)",                "System",  ffplay_app_main,              8192,  false},
    {"top",                  "Processes, CPU, RAM usage",                                 "System",  bnu_top_app_main,             0,     false},
    {"input_bridge",         "Keyboard and mouse for another device, USB or Bluetooth",   "System",  input_bridge_app_main,        6144,  true },
    {"usbkeyboard",          "Alias of input_bridge usb",                                 "System",  input_bridge_app_main,        6144,  true },
    {"wev",                  "Print raw input events",                                    "System",  bnu_wev_app_main,             0,     false},

    /* Storage - filesystems, partitions, and file management. */
    {"archive",              "Browse a .zip or .tar.gz/.tgz archive's contents",          "Storage", archive_app_main,             8192,  false},
    {"archive-extract",      "Extract a .zip or .tar.gz/.tgz archive",                    "Storage", bnu_archive_extract_app_main, 0,     false},
    {"bparted",              "Manage partitions",                                         "Storage", bparted_app_main,             8192,  false},
    {"cat",                  "Print file contents",                                       "Storage", bnu_cat_app_main,             0,     false},
    {"cp",                   "Copy a file",                                               "Storage", bnu_cp_app_main,              0,     false},
    {"df",                   "Show mounted filesystems' space usage",                     "Storage", bnu_df_app_main,              0,     false},
    {"du",                   "Show a file or directory tree's disk usage",                "Storage", bnu_du_app_main,              0,     false},
    {"file",                 "Identify a file's type",                                    "Storage", bnu_file_app_main,            0,     false},
    {"filemanager",          "Browse and manage files",                                   "Storage", filemanager_app_main,         8192,  false},
    {"find",                 "Recursively search a directory tree for matching entries",  "Storage", bnu_find_app_main,            0,     false},
    {"head",                 "Print the first part of a file",                            "Storage", bnu_head_app_main,            0,     false},
    {"ls",                   "List directory contents",                                   "Storage", bnu_ls_app_main,              0,     false},
    {"lsblk",                "List storage devices",                                      "Storage", bnu_lsblk_app_main,           0,     false},
    {"mkdir",                "Create directories",                                        "Storage", bnu_mkdir_app_main,           0,     false},
    {"mount",                "Mount storage devices",                                     "Storage", bnu_mount_app_main,           0,     false},
    {"mv",                   "Move or rename a file",                                     "Storage", bnu_mv_app_main,              0,     false},
    {"pwd",                  "Print the current directory",                               "Storage", bnu_pwd_app_main,             0,     false},
    {"rm",                   "Remove files and directories",                              "Storage", bnu_rm_app_main,              0,     false},
    {"storage",              "Manage files",                                              "Storage", storage_commands_app_main,    8192,  false},
    {"tail",                 "Print the last part of a file",                             "Storage", bnu_tail_app_main,            0,     false},
    {"tar",                  "Create, list, or extract a .tar.gz archive",                "Storage", bnu_tar_app_main,             0,     false},
    {"touch",                "Create files or update timestamps",                         "Storage", bnu_touch_app_main,           0,     false},
    {"unmount",              "Unmount storage devices",                                   "Storage", bnu_unmount_app_main,         0,     false},
    {"unzip",                "List or extract a .zip archive",                            "Storage", bnu_unzip_app_main,           0,     false},
    {"zip",                  "Create a .zip archive",                                     "Storage", bnu_zip_app_main,             0,     false},

    /* Network - Wi-Fi, web, and remote-access tools. */
    {"browser",              "Browse web pages",                                          "Network", browser_app_main,             16384, false},
    {"curl",                 "Transfer data from URLs",                                   "Network", bnu_curl_app_main,            16384, false},
    {"printers",             "Discover and use network printers",                        "Network", printers_app_main,            8192,  true },
    {"speedtest",            "Measure internet speed over the current connection",        "Network", speedtest_app_main,           6144,  true },
    {"ssh",                  "Connect to an SSH server",                                  "Network", ssh_app_main,                 16384, false},
    {"ssh-keygen",           "Generate SSH keys",                                         "Network", ssh_keygen_app_main,          16384, false},
    {"sftp",                 "Browse/download files over SFTP",                           "Network", sftp_app_main,                16384, false},
    {"telnet",               "Connect to a Telnet server",                               "Network", telnet_app_main,               0,     false},
    {"nc",                   "TCP/UDP client, listener, and port scanner (netcat-style)", "Network", nc_app_main,                  0,     false},
    {"network",              "Connections, internet route, sharing, mobile data",         "Network", network_app_main,             6144,  false},
    {"nmap",                 "Host discovery and TCP/UDP port scanner (nmap-style)",      "Network", nmap_app_main,                0,     false},
    {"ping",                 "Send ICMP echo requests to a host",                         "Network", bnu_ping_app_main,            0,     false},
    {"webui",                "Start the web interface",                                   "Network", webui_app_main,               0,     false},
    {"wget",                 "Download files from URLs",                                  "Network", bnu_wget_app_main,            16384, false},
    {"wifi",                 "Manage Wi-Fi connections",                                  "Network", wifi_app_main,                8192,  false},

    /* Radio - Bluetooth, infrared, NRF24, and other device buses. */
    {"bluetooth",            "Scan and manage Bluetooth devices",                         "Radio",   bluetooth_app_main,           8192,  false},
    {"bluetooth_hid_host",   "Connect a Bluetooth keyboard or gamepad to Bruce",          "Radio",   bluetooth_hid_host_app_main,  0,     false},
    {"device_bus",           "Inspect device buses",                                      "Radio",   device_bus_app_main,          3072,  false},
    {"hal",                  "List the board's hardware devices and their state",          "Radio",   hal_app_main,                 3072,  false},
    {"extmod",               "Set up external modules",                                   "System",  extmod_app_main,    6144,  true },
    {"gps",                  "Show GPS status or record a GPX track",                      "Radio",   gps_app_main,                 6144,  true },
    {"input",                "Inspect input devices",                                     "Radio",   input_app_main,               3072,  false},
    {"ir",                   "Control infrared devices",                                  "Radio",   ir_app_main,                  0,     false},
    {"nrf24",                "Control NRF24 radios",                                      "Radio",   nrf24_app_main,               0,     false},
    {"rf",                   "Scan with sub-GHz radio modules",                           "Radio",   rf_app_main,                  0,     false},
    {"remote",               "Send a .sub or .ir file's signals as a remote's buttons",   "Radio",   remote_app_main,              0,     false},
    {"serialmon",            "Serial monitor for a USB serial adapter in Host mode",      "Radio",   serialmon_app_main,           0,     false},
    {"signalmon",            "Show cellular signal and registration status",              "Radio",   signalmon_app_main,           6144,  false},

    /* Runtime - ELF, JS, and Wasm application loaders. */
    {"elf",                  "Run ELF applications",                                      "Runtime", elf_loader__app_main,         0,     false},
    {"js",                   "Run JavaScript applications",                               "Runtime", js_loader__app_main,          0,     false},
#if CONFIG_BRUCE_WASM_BUILTIN
    {"wasm",                 "Run WebAssembly applications",                              "Runtime", wasm_loader__app_main,        0,     false},
#endif

    /* Shell - terminals, shells, and command frontends. */
    {"serial_commands",      "Run the terminal command service",                          "Shell",   serial_commands_app_main,     3072,  false},
    {"shell",                "Run the command shell",                                     "Shell",   shell_app_main,               8192,  false},
    {"stty",                 "Configure terminal settings",                               "Shell",   bnu_stty_app_main,            0,     false},
    {"terminal",             "Open a terminal",                                           "Shell",   terminal_app_main,            0,     false},

    /* Content - viewing and editing text and images. */
    {"base64",               "Base64 encode or decode data",                              "Content", bnu_base64_app_main,          0,     false},
    {"crc32",                "Print CRC-32 checksums",                                    "Content", bnu_crc32_app_main,           0,     false},
    {"cut",                  "Extract fields or characters from lines",                   "Content", bnu_cut_app_main,             0,     false},
    {"grep",                 "Search for text in files or stdin",                         "Content", bnu_grep_app_main,            0,     false},
    {"gunzip",               "Decompress a .gz file",                                     "Content", bnu_gunzip_app_main,          0,     false},
    {"gzip",                 "Compress a file to .gz",                                    "Content", bnu_gzip_app_main,            0,     false},
    {"image",                "View image files",                                          "Content", image_app_main,               8192,  false},
    {"less",                 "Page through text",                                         "Content", bnu_less_app_main,            0,     false},
    {"md5sum",               "Print MD5 checksums",                                       "Content", bnu_md5sum_app_main,          0,     false},
    {"player",               "Play audio files",                                          "Content", player_app_main,              0,     false},
    {"recorder",             "Record sound from the microphone",                          "Content", recorder_app_main,            6144,  true },
    {"rev",                  "Reverse the characters of each line",                       "Content", bnu_rev_app_main,             0,     false},
    {"sed",                  "Edit text with a stream editor script",                     "Content", bnu_sed_app_main,             0,     false},
    {"seq",                  "Print a sequence of numbers",                               "Content", bnu_seq_app_main,             0,     false},
    {"sha256sum",            "Print SHA-256 checksums",                                   "Content", bnu_sha256sum_app_main,       0,     false},
    {"sort",                 "Sort the lines of a file or stdin",                         "Content", bnu_sort_app_main,            0,     false},
    {"tee",                  "Copy stdin to stdout and to files",                         "Content", bnu_tee_app_main,             0,     false},
    {"text",                 "Edit text files",                                           "Content", text_app_main,                0,     false},
    {"tr",                   "Translate, delete, or squeeze characters",                  "Content", bnu_tr_app_main,              0,     false},
    {"uniq",                 "Filter out repeated adjacent lines",                        "Content", bnu_uniq_app_main,            0,     false},
    {"wc",                   "Count lines, words, and bytes",                             "Content", bnu_wc_app_main,              0,     false},
    {"wl-copy",              "Copy stdin or a file to the clipboard",                     "Content", bnu_wl_copy_app_main,         0,     false},
    {"wl-paste",             "Print the clipboard to stdout",                             "Content", bnu_wl_paste_app_main,        0,     false},
    {"xxd",                  "Make a hexadecimal dump",                                   "Content", bnu_xxd_app_main,             0,     false},
};

static const bruce_loader_descriptor_t default_loaders[] = {
    {".elf",  "elf"      },
    {".wasm", "wasm"     },
    {".js",   "js"       },
    {".sh",   "shell"    },
    {".jpg",  "image"    },
    {".jpeg", "image"    },
    {".png",  "image"    },
    {".gif",  "image"    },
    {".txt",  "text"     },
    {".json", "text"     },
    {".conf", "text"     },
    {".sub",  "remote"   },
    {".ir",   "remote"   },
};
// clang-format on

void app_runner__register_defaults(void) {
    bruce_result_t registered =
        app_runner__register_all(s_default_apps, sizeof(s_default_apps) / sizeof(s_default_apps[0]));
    if (registered != BRUCE_OK) {
        ESP_LOGE(
            "boot", "app_runner__register_all() failed: %d (duplicate or malformed entry?)", (int)registered
        );
    }

    bruce_result_t loaders_registered = app_runner__register_loaders_all(
        default_loaders, sizeof(default_loaders) / sizeof(default_loaders[0])
    );
    if (loaders_registered != BRUCE_OK) {
        ESP_LOGE(
            "boot",
            "app_runner__register_loaders_all() failed: %d (duplicate or malformed entry?)",
            (int)loaders_registered
        );
    }

    elf_loader__init();
}

bool init_storage(void) {
    bool storage_ok = storage__init();
    if (!storage_ok) printf("Storage initialization failed\n");

    disk__mount_sd_boot();
    return storage_ok;
}

bool init_user_interface(void) {
    bool ui_ok = display__init() == BRUCE_OK;
    if (!ui_ok) printf("Display initialization failed; continuing without LCD\n");
    return ui_ok;
}

#if CONFIG_BRUCE_QEMU_TEST_MODE
void quemu_test_mode__wait_for_serial_ready(void) {
#define MAIN_SERIAL_READY_TIMEOUT_MS 1000
    if (!serial_commands__wait_ready(MAIN_SERIAL_READY_TIMEOUT_MS)) {
        printf("Serial command frontend failed to start\n");
    }
    printf("\n\nQEMU READY\n\n");
    fflush(stdout);

    if (app_runner__run_command(CONFIG_BRUCE_QEMU_TEST_BOOT_COMMAND, BRUCE_LAUNCH_BACKGROUND) < 0) {
        printf("Failed to launch QEMU test boot command: %s\n", CONFIG_BRUCE_QEMU_TEST_BOOT_COMMAND);
    }
    return;
}
#endif

void app_main(void) {
    ESP_LOGW("boot", "reset reason: %d", (int)esp_reset_reason());
    device__power_management_init();
    hal__init();

    bool storage_ok = init_storage();
    if (storage_ok && !config__init()) printf("Configuration is unavailable; using in-memory defaults\n");
    if (storage_ok) external_modules__init();
    if (storage_ok && !process__environment_init()) {
        printf("Global environment configuration is unavailable\n");
    }
    if (stdio__init() != BRUCE_OK) printf("USB serial console initialization failed\n");
    if (event_loop__init() != BRUCE_OK) printf("Core event loop initialization failed\n");

    bool ui_ok = init_user_interface();
    device__keyboard_light_apply(true);
    led__init();

    app_runner__register_defaults();
    ethernet__start();
    cellular__start();
    usb__init();

    autostart__run(ui_ok);

#if CONFIG_BRUCE_QEMU_TEST_MODE
    quemu_test_mode__wait_for_serial_ready();
    return;
#endif

    esp_log_level_set("*", ESP_LOG_INFO);
}
