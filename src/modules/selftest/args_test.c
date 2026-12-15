#include "args_test.h"

#include <stdio.h>
#include <string.h>

#include "args.h"
#include "core_sdk/app_runner.h"
#include "modules/bluetooth/bluetooth_app.h"
#include "modules/bluetooth_hid_host/bluetooth_hid_host_app.h"
#include "modules/bnu/bnu_app.h"
#include "modules/clock/clock_app.h"
#include "modules/config/config_app.h"
#include "modules/ir/ir_app.h"
#include "modules/loaders/elf/elf_loader_app.h"
#include "modules/loaders/image/image_loader_app.h"
#include "modules/loaders/js/js_loader_app.h"
#include "modules/nrf24/nrf24_app.h"
#include "modules/rf/rf_app.h"
#include "modules/nc/nc_app.h"
#include "modules/nmap/nmap_app.h"
#include "modules/utils/man/man_app.h"
#include "modules/utils/notify/notify_app.h"
#include "modules/utils/process/process_app.h"
#include "modules/utils/terminal/terminal_app.h"
#include "modules/webui/webui_app.h"
#include "modules/wifi/wifi_app.h"

static bool selftest__args_named_positionals(void) {
    ArgParser *root = ap_new_parser();
    if (root == NULL) return false;
    ArgParser *connect = ap_new_cmd(root, "connect join");
    if (connect == NULL) {
        ap_free(root);
        return false;
    }
    ap_add_optional_arg(connect, "ssid", "Network name");
    ap_add_optional_arg(connect, "password", "Network password");
    ap_add_flag(connect, "gui");
    ap_unknown_options_as_args(connect);

    char *argv[] = {"wifi", "join", "Test Network", "-secret", "--gui"};
    bool parsed = ap_parse(root, 5, argv);
    bool ok = parsed && ap_get_status(root) == AP_STATUS_OK && ap_get_cmd_parser(root) == connect &&
              ap_get_parent(connect) == root && strcmp(ap_get_arg(connect, "ssid"), "Test Network") == 0 &&
              strcmp(ap_get_arg(connect, "password"), "-secret") == 0 &&
              ap_get_arg(connect, "missing") == NULL && ap_found(connect, "gui");
    ap_free(root);
    return ok;
}

static bool selftest__args_nonfatal_status(void) {
    ArgParser *required = ap_new_parser();
    if (required == NULL) return false;
    ap_add_required_arg(required, "value", "Required value");
    char *missing_argv[] = {"required"};
    bool missing_ok =
        !ap_parse(required, 1, missing_argv) && ap_get_status(required) == AP_STATUS_INVALID_ARGUMENT;
    ap_free(required);

    ArgParser *help = ap_new_parser();
    if (help == NULL) return false;
    ap_set_helptext(help, "Parser help test.");
    char *help_argv[] = {"example", "--help"};
    bool help_ok = !ap_parse(help, 2, help_argv) && ap_get_status(help) == AP_STATUS_HELP;
    ap_free(help);
    return missing_ok && help_ok;
}

static bool selftest__args_trailing_positionals(void) {
    ArgParser *parser = ap_new_parser();
    if (parser == NULL) return false;
    ap_add_required_arg(parser, "path", "Input path");
    ap_allow_extra_args(parser);
    ap_first_pos_arg_ends_option_parsing(parser);
    char *argv[] = {"loader", "/apps/example.elf", "--literal", "two words"};
    bool parsed = ap_parse(parser, 4, argv);
    bool ok = parsed && strcmp(ap_get_arg(parser, "path"), "/apps/example.elf") == 0 &&
              ap_count_args(parser) == 3 && strcmp(ap_get_arg_at_index(parser, 1), "--literal") == 0 &&
              strcmp(ap_get_arg_at_index(parser, 2), "two words") == 0;
    ap_free(parser);
    return ok;
}

static bool selftest__args_module_help(void) {
    char *argv[] = {"app", "--help"};
    typedef int (*entry_t)(int argc, char **argv);
    static const entry_t entries[] = {
        bluetooth_app_main,
        bluetooth_hid_host_app_main,
        bnu_pwd_app_main,
        bnu_shutdown_app_main,
        bnu_reboot_app_main,
        clock_app_main,
        config_app_main,
        ir_app_main,
        elf_loader__app_main,
        image_app_main,
        js_loader__app_main,
        nrf24_app_main,
        rf_app_main,
        notify_app_main,
        man_app_main,
        process_app_main,
        nc_app_main,
        nmap_app_main,
        terminal_app_main,
        webui_app_main,
        wifi_app_main,
    };
    for (size_t i = 0; i < sizeof(entries) / sizeof(entries[0]); ++i) {
        if (entries[i](2, argv) != BRUCE_OK) return false;
    }
    return true;
}

static volatile bool s_help_target_received_help;

static int selftest__args_help_target(int argc, char **argv) {
    s_help_target_received_help =
        argc == 2 && strcmp(argv[0], "selftest_help_target") == 0 && strcmp(argv[1], "--help") == 0;
    return BRUCE_OK;
}

static bool selftest__args_help_integration(void) {
    bruce_result_t registered = app_runner__register(
        "selftest_help_target", "Manual integration probe", "Test", selftest__args_help_target, 0
    );
    if (registered != BRUCE_OK && registered != BRUCE_ERR_ALREADY_EXISTS) return false;

    s_help_target_received_help = false;
    char *argv[] = {"man", "selftest_help_target"};
    return man_app_main(2, argv) == BRUCE_OK && s_help_target_received_help;
}

static bool selftest__args_wifi_integration(void) {
    char *help_argv[] = {"wifi", "help", "connect"};
    char *missing_argv[] = {"wifi", "add", "ssid-only"};
    char *unknown_argv[] = {"wifi", "ap", "unknown"};
    char *status_argv[] = {"wifi", "status"};
    return wifi_app_main(3, help_argv) == 0 && wifi_app_main(3, missing_argv) == -1 &&
           wifi_app_main(3, unknown_argv) == -1 && wifi_app_main(2, status_argv) == 0;
}

/* "-h"/"-v" are only ArgParser's own --help/--version shortcuts while a
 * command hasn't claimed that same letter for its own option (bnu_disk_app.c
 * claims "h" for human-readable sizes; nc_app.c claims "v" for --verbose,
 * which used to collide silently with the auto-installed -v/--version --
 * see args.c's ap_parse_level()). "--help"/"--version" always mean
 * help/version; only the one-letter form has this opt-out. */
static bool selftest__args_short_flag_opt_out(void) {
    ArgParser *unclaimed = ap_new_parser();
    if (unclaimed == NULL) return false;
    ap_set_version(unclaimed, "unclaimed 1.0");
    char *dash_v_argv[] = {"app", "-v"};
    bool unclaimed_ok = !ap_parse(unclaimed, 2, dash_v_argv) && ap_get_status(unclaimed) == AP_STATUS_VERSION;
    ap_free(unclaimed);

    ArgParser *claimed_h = ap_new_parser();
    if (claimed_h == NULL) return false;
    ap_add_flag(claimed_h, "h");
    char *dash_h_argv[] = {"app", "-h"};
    bool claimed_h_ok =
        ap_parse(claimed_h, 2, dash_h_argv) && ap_get_status(claimed_h) == AP_STATUS_OK && ap_found(claimed_h, "h");
    ap_free(claimed_h);

    ArgParser *claimed_v = ap_new_parser();
    if (claimed_v == NULL) return false;
    ap_set_version(claimed_v, "claimed 1.0");
    ap_add_flag(claimed_v, "v");
    bool claimed_v_ok =
        ap_parse(claimed_v, 2, dash_v_argv) && ap_get_status(claimed_v) == AP_STATUS_OK && ap_found(claimed_v, "v");
    ap_free(claimed_v);

    /* Even with "v" claimed, "--version" itself has no opt-out. */
    ArgParser *claimed_v_long = ap_new_parser();
    if (claimed_v_long == NULL) return false;
    ap_set_version(claimed_v_long, "claimed 1.0");
    ap_add_flag(claimed_v_long, "v");
    char *long_version_argv[] = {"app", "--version"};
    bool long_version_ok =
        !ap_parse(claimed_v_long, 2, long_version_argv) && ap_get_status(claimed_v_long) == AP_STATUS_VERSION;
    ap_free(claimed_v_long);

    return unclaimed_ok && claimed_h_ok && claimed_v_ok && long_version_ok;
}

bool selftest__run_args_case(void) {
    bool ok = selftest__args_named_positionals() && selftest__args_nonfatal_status() &&
              selftest__args_trailing_positionals() && selftest__args_module_help() &&
              selftest__args_wifi_integration() && selftest__args_help_integration() &&
              selftest__args_short_flag_opt_out();
    printf("[selftest] args: %s\n", ok ? "OK" : "failed");
    return ok;
}
