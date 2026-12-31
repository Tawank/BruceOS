set(BRUCE_NETWORK_SOURCES
    "modules/network/network_app.c"
    "modules/network/network_address.c"
    "modules/network/network_cli.c"
    "modules/network/network_common.c"
    "modules/network/network_connections.c"
    "modules/network/network_devices.c"
    "modules/network/network_mobile.c"
    "modules/network/network_vlan.c"
)

set(BRUCE_SELFTEST_SOURCES
    "modules/selftest/args_test.c"
    "modules/selftest/app_config_test.c"
    "modules/selftest/app_runner_test.c"
    "modules/selftest/archive_test.c"
    "modules/selftest/audio_test.c"
    "modules/selftest/base64_test.c"
    "modules/selftest/bluetooth_test.c"
    "modules/selftest/hid_text_test.c"
    "modules/selftest/clock_test.c"
    "modules/selftest/clock_model_test.c"
    "modules/selftest/bnu_test.c"
    "modules/selftest/bnu_sed_test.c"
    "modules/selftest/compress_test.c"
    "modules/selftest/curve25519_test.c"
    "modules/selftest/config_test.c"
    "modules/selftest/device_test.c"
    "modules/selftest/dialog_test.c"
    "modules/selftest/display_test.c"
    "modules/selftest/elf_loader_test.c"
    "modules/selftest/elf_loader_xip_fixture.c"
    "modules/selftest/fake_elf.c"
    "modules/selftest/filemanager_network_test.c"
    "modules/selftest/filemanager_pathicons_test.c"
    "modules/selftest/filetype_test.c"
    "modules/selftest/gpio_bus_test.c"
    "modules/selftest/gps_test.c"
    "modules/selftest/appdata_test.c"
    "modules/selftest/cellular_test.c"
    "modules/selftest/core_launcher_test.c"
    "modules/selftest/hash_test.c"
    "modules/selftest/html_test.c"
    "modules/selftest/icmp_test.c"
    "modules/selftest/icon_test.c"
    "modules/selftest/image_test.c"
    "modules/selftest/input_test.c"
    "modules/selftest/ir_test.c"
    "modules/selftest/launcher_test.c"
    "modules/selftest/loader_test.c"
    "modules/selftest/man_test.c"
    "modules/selftest/memory_test.c"
    "modules/selftest/net_test.c"
    "modules/selftest/notification_test.c"
    "modules/selftest/nrf24_test.c"
    "modules/selftest/partition_manager_test.c"
    "modules/selftest/clipboard_test.c"
    "modules/selftest/permission_test.c"
    "modules/selftest/selftest.c"
    "modules/selftest/storage_test.c"
    "modules/selftest/process_test.c"
    "modules/selftest/shell_test.c"
    "modules/selftest/ssh_sftp_test.c"
    "modules/selftest/stdio_test.c"
    "modules/selftest/terminal_test.c"
    "modules/selftest/udp_test.c"
    "modules/selftest/wasm_bruce_sdk_test.c"
    "modules/selftest/wifi_test.c")

# BLE scanning's host-stack backend: NimBLE on every BLE-only target (see
# boards/*/sdkconfig.defaults.esp32s3), Bluedroid where Classic BT HID host
# (bluetooth_hid_host.c) also needs it. Mirrors the same choice in ESP-IDF's own
# esp_hid/CMakeLists.txt.
if(CONFIG_BT_NIMBLE_ENABLED)
    set(BRUCE_BLUETOOTH_BACKEND_SRC "core/bluetooth/bluetooth_nimble.c")
else()
    set(BRUCE_BLUETOOTH_BACKEND_SRC "core/bluetooth/bluetooth_bluedroid.c")
endif()

# Selftests only in QEMU test builds; the WebAssembly loader only when built
# in (see Kconfig.projbuild). main.c registers their commands to match.
set(BRUCE_OPTIONAL_SOURCES)
if(CONFIG_BRUCE_QEMU_TEST_MODE)
    list(APPEND BRUCE_OPTIONAL_SOURCES ${BRUCE_SELFTEST_SOURCES})
endif()
if(CONFIG_BRUCE_WASM_BUILTIN)
    list(APPEND BRUCE_OPTIONAL_SOURCES
         "modules/loaders/wasm/wasm_loader_app.c"
         "modules/loaders/wasm/wasm_bruce_host_adapter.c")
endif()

idf_component_register(SRCS
                    "main.c"
                     "core/app_config/app_config.c"
                     "core/app_runner/app_runner.c"
                     "core/appdata/appdata.c"
                     "core/archive/archive.c"
                     "core/archive/archive_zip.c"
                     "core/audio/audio.c"
                     "hal/hal_audio.c"
                     "hal/drivers/audio/i2s.c"
                     "hal/drivers/audio/pdm_mic.c"
                     "hal/drivers/audio/pwm_buzzer.c"
                     "hal/hal_audio_usb.c"
                    "core/autostart/autostart.c"
                    "core/base64/base64.c"
                    "core/bluetooth/bluetooth.c"
                    "core/bluetooth/bluetooth_link.c"
                    "core/bluetooth/bluetooth_gatt.c"
                    "${BRUCE_BLUETOOTH_BACKEND_SRC}"
                    "core/bluetooth/bluetooth_hid_host.c"
                    "core/bluetooth/bluetooth_hid_device.c"
                    "core/cellular/cellular.c"
                    "core/cellular/cmux.c"
                    "core/clock/clock.c"
                    "core/compress/compress.c"
                    "core/config/config.c"
                    "core/dialog/dialog.c"
                    "core/dialog/dialog_choice.c"
                    "core/dialog/dialog_gui_common.c"
                    "core/dialog/dialog_input.c"
                    "core/dialog/dialog_message.c"
                    "core/dialog/dialog_pick_file.c"
                    "core/dialog/dialog_term.c"
                    "core/dialog/dialog_time.c"
                    "core/dialog/dialog_viewer.c"
                    "core/device/device.c"
                    "core/display/display.c"
                    "core/display/display_draw.c"
                    "core/display/display_driver.c"
                    "core/display/display_font_bitmap.c"
                    "core/display/display_overlay.c"
                    "core/display/display_text.c"
                    "core/disk/disk.c"
                    "core/format/format.c"
                    "core/gpio/gpio.c"
                    "core/gps/gps.c"
                    "core/external_modules/external_modules.c"
                    "core/external_modules/external_config.c"
                    "core/external_modules/external_gps.c"
                    "core/external_modules/external_radio.c"
                    "core/external_modules/external_ports.c"
                    "core/external_modules/external_i2c.c"
                    "core/external_modules/external_audio.c"
                    "core/haptic/haptic.c"
                    "core/device/keyboard_light.c"
                    "core/led/led.c"
                    "core/device/device_awake.c"
                    "core/device/device_idle.c"
                    "core/device/device_pm.c"
                    "core/motion/motion.c"
                    "core/hash/hash.c"
                    "core/html/html_entities.c"
                    "core/html/html_events.c"
                    "core/html/html_parser.c"
                    "core/html/html_tags.c"
                    "core/html/html_url.c"
                    "core/icmp/icmp.c"
                    "core/icon/icon.c"
                    "core/http/http.c"
                    "core/http/http_async.c"
                    "core/image/image.c"
                    "core/image/gif/gif.c"
                    "core/image/jpg/jpg.c"
                    "core/image/png/png.c"
                    "core/image/reader.c"
                    "core/image/render.c"
                    "core/i2c/i2c.c"
                    "core/uart/uart.c"
                    "core/event_loop/event_loop.c"
                     "core/ir/ir.c"
                    "core/ext_mem_loader/ext_mem_loader.c"
                    "core/filetype/filetype.c"
                     "core/launcher/launcher.c"
                    "core/lib/lib.c"
                    "core/lvgl/lvgl_port.c"
                    "core/lib/lib_symbols.c"
                     "core/launcher/launcher_tree.c"
                     "core/manifest/manifest.c"
                    "core/memory/memory.c"
                    "core/memory/memory_external.c"
                    "core/memory/memory_layout.c"
                    "core/memory/memory_reclaim.c"
                    "core/memory/memory_rtc.c"
                    "core/net/net.c"
                    "core/network/network.c"
                    "core/network/neighbor_dns.c"
                    "core/network/mac_vendor.c"
                    "core/network/ethernet.c"
                    "core/network/ethernet_bridge.c"
                    "core/notification/notification.c"
                    "core/nrf24/nrf24.c"
                    "core/partition_manager/partition_manager.c"
                    "core/clipboard/clipboard.c"
                    "core/permission/permission.c"
                    "core/pubsub/pubsub.c"
                    "core/result/result.c"
                    "core/rf/rf.c"
                    "core/rf/rf_decode.c"
                    "core/rf/rf_detect.c"
                    "core/rf/rf_listen.c"
                    "core/rf/rf_rcswitch.c"
                    "core/stdio/stdio.c"
                     "core/spi/spi.c"
                     "core/coprocessor/coprocessor.c"
                     "core/ssh/curve25519_fast.c"
                     "core/ssh/ssh.c"
                    "core/storage/storage.c"
                    "core/status_icon/status_icon.c"
                     "core/process/process.c"
                      "core/process/process_api.c"
                      "core/process/process_environment.c"
                      "core/process/process_stack_guard.c"
                      "core/process/runtime_timer.c"
                    "core/tcp/tcp.c"
                    "core/udp/udp.c"
                    "core/wifi/wifi_common.c"
                     "core/http_server/http_server.c"
                     "modules/apps/apps_app.c"
                     "modules/archive/archive_app.c"
                     "modules/bootanimation/bootanimation_app.c"
                     "modules/bruce_launcher/bruce_launcher_app.c"
                    "modules/bruce_launcher/bruce_launcher_config.c"
                    "modules/bruce_launcher/bruce_launcher_icons.c"
                    "modules/bruce_launcher/bruce_launcher_menu.c"
                    "modules/bruce_launcher/bruce_launcher_menu_editor.c"
                    "modules/bnu/bnu_app.c"
                    "modules/bnu/bnu_fs_app.c"
                    "modules/bnu/bnu_disk_app.c"
                    "modules/bnu/bnu_sys_app.c"
                    "modules/bnu/bnu_net_app.c"
                    "modules/bnu/bnu_pager_app.c"
                    "modules/bnu/bnu_hash_app.c"
                    "modules/bnu/bnu_grep_app.c"
                    "modules/bnu/bnu_sed_app.c"
                    "modules/bnu/bnu_wc_app.c"
                    "modules/bnu/bnu_text_app.c"
                    "modules/bnu/bnu_xxd_app.c"
                    "modules/bnu/bnu_clipboard_app.c"
                    "modules/bnu/bnu_memorydump_app.c"
                    "modules/bnu/bnu_compress_app.c"
                    "modules/bnu/bnu_archive_app.c"
                    "modules/bluetooth/bluetooth_app.c"
                    "modules/bluetooth/bluetooth_beacon.c"
                    "modules/bluetooth/idasen.c"
                    "modules/bluetooth/bluetooth_explorer.c"
                    "modules/bluetooth_hid_host/bluetooth_hid_host_app.c"
                    "hal/hal.c"
                    "hal/hal_battery.c"
                    "hal/hal_charger.c"
                    "hal/hal_coprocessor.c"
                    "hal/hal_display.c"
                    "hal/hal_encoder.c"
                    "hal/hal_gpio.c"
                    "hal/hal_haptic.c"
                    "hal/hal_hog.c"
                    "hal/hal_i2c.c"
                    "hal/hal_imu.c"
                    "hal/hal_ir.c"
                    "hal/hal_keypad.c"
                    "hal/hal_led.c"
                    "hal/hal_led_strip.c"
                    "hal/hal_rmt.c"
                    "hal/hal_nrf24.c"
                    "hal/hal_rail.c"
                    "hal/hal_rf.c"
                    "hal/hal_sd.c"
                    "hal/hal_spi.c"
                    "hal/hal_touch.c"
                    "hal/hal_uart.c"
                    "hal/drivers/battery/adc_battery.c"
                    "hal/drivers/battery/axp_battery.c"
                    "hal/drivers/battery/bq27220.c"
                    "hal/drivers/charger/sy6970.c"
                    "hal/drivers/coprocessor/hosted.c"
                    "core/hid/hid_gamepad.c"
                    "core/hid/hid_keyboard.c"
                    "core/hid/hid_text.c"
                    "core/pointer/pointer.c"
                    "core/usb/usb.c"
                    "core/usb/usb_device.c"
                    "core/usb/usb_drive.c"
                    "core/usb/usb_ethernet.c"
                    "core/usb/usb_host.c"
                    "core/usb/usb_serial.c"
                    "hal/drivers/display/lcd.c"
                    "hal/drivers/display/mipi_dsi.c"
                    "hal/drivers/display/uc8253.c"
                    "hal/drivers/encoder/quadrature.c"
                    "hal/drivers/gpio/aw9523.c"
                    "hal/drivers/gpio/xl9555.c"
                    "hal/drivers/haptic/drv2605.c"
                    "hal/drivers/imu/bhi260ap.c"
                    "hal/drivers/imu/icm20948.c"
                    "hal/drivers/ir/rmt_ir.c"
                    "hal/drivers/keypad/matrix.c"
                    "hal/drivers/keypad/tca8418.c"
                    "hal/drivers/led/pwm_led.c"
                    "hal/drivers/led/ws2812.c"
                    "hal/drivers/pmic/axp192.c"
                    "hal/drivers/power/esp_ldo.c"
                    "hal/drivers/rf/cc1101.c"
                    "hal/drivers/rf/nrf24l01.c"
                    "hal/drivers/rf/sx1262.c"
                    "hal/drivers/sd/sdmmc.c"
                    "hal/drivers/sd/spi.c"
                    "hal/drivers/touch/cst3530.c"
                    "hal/drivers/touch/ft5x06.c"
                    "hal/drivers/touch/gt9895.c"
                    "hal/drivers/touch/hi8561_touch.c"
                    "modules/hal/hal_app.c"
                    "modules/clock/clock_app.c"
                    "modules/clock/clock_gui.c"
                    "modules/clock/clock_model.c"
                    "modules/clock/clock_overlay.c"
                    "modules/clock/clock_screens.c"
                    "modules/config/config_app.c"
                    "modules/extmod/extmod_app.c"
                    "modules/extmod/extmod_devices.c"
                    "modules/extmod/extmod_ports.c"
                    "modules/extmod/extmod_i2c.c"
                    "modules/extmod/extmod_audio.c"
                    "modules/device_bus/device_bus_app.c"
                     "modules/filemanager/filemanager_app.c"
                     "modules/filemanager/filemanager_actions.c"
                     "modules/filemanager/filemanager_clipboard.c"
                     "modules/filemanager/filemanager_network.c"
                     "modules/filemanager/filemanager_pathicons.c"
                     "modules/browser/browser_app.c"
                     "modules/browser/browser_css.c"
                     "modules/browser/browser_debug.c"
                     "modules/browser/browser_document.c"
                     "modules/browser/browser_history.c"
                     "modules/browser/browser_image_cache.c"
                     "modules/browser/browser_layout.c"
                     "modules/browser/browser_page.c"
                     "modules/browser/browser_render.c"
                     "modules/browser/browser_store.c"
                     "modules/browser/browser_download.c"
                     "modules/browser/browser_style.c"
                     "modules/input/input_app.c"
                    "modules/input/input_buttons.c"
                    "modules/input/input_encoder.c"
                    "modules/input/input_hotkey.c"
                    "modules/input/input_keyboard.c"
                    "modules/input/input_touch.c"
                     "modules/loaders/elf/elf_loader_app.c"
                     "modules/loaders/elf/elf_loader_sdk_symbols.c"
                     "modules/loaders/image/image_loader_app.c"
                      "modules/loaders/js/audio_js.c"
                     "modules/loaders/js/dialog_js.c"
                    "modules/loaders/js/display_js.c"
                     "modules/loaders/js/icon_js.c"
                     "modules/loaders/js/js_source.c"
                     "modules/loaders/js/js_stdlib.c"
                    "modules/loaders/js/keyboard_js.c"
                    "modules/loaders/js/ir_js.c"
                    "modules/loaders/js/notification_js.c"
                    "modules/loaders/js/js_loader_app.c"
                    "modules/loaders/js/runtime_js.c"
                    "modules/loaders/js/serial_js.c"
                    "modules/loaders/js/storage_js.c"
                    "modules/loaders/js/bluetooth_js.c"
                     "modules/loaders/js/wifi_js.c"
                     "modules/shell/shell_app.c"
                     "modules/shell/shell_arith.c"
                     "modules/shell/shell_array.c"
                     "modules/shell/shell_condition.c"
                     "modules/shell/shell_compound.c"
                     "modules/shell/shell_brace.c"
                     "modules/shell/shell_console.c"
                     "modules/shell/shell_glob.c"
                     "modules/shell/shell_history.c"
                     "modules/shell/shell_line_editor.c"
                    "modules/shell/shell_parser.c"
                    "modules/shell/shell_executor.c"
                      "modules/shell/shell_builtins.c"
                      "modules/shell/shell_jobs.c"
                     "modules/system_menu/system_menu_app.c"
                     ${BRUCE_OPTIONAL_SOURCES}
                    "modules/ssh/ssh_app.c"
                    "modules/ssh/ssh_sftp_app.c"
                     "modules/nc/nc_app.c"
                     "modules/nmap/nmap_app.c"
                     "modules/ffplay/ffplay_app.c"
                     "modules/player/player_app.c"
                     "modules/recorder/recorder_app.c"
                     "modules/recorder/recorder_spectrum.c"
                     "modules/recorder/recorder_take.c"
                     "modules/input_bridge/input_bridge_app.c"
                     "modules/text/text_app.c"
                     "modules/utils/launcher/launcher_app.c"
                     "modules/utils/man/man_app.c"
                     "modules/utils/serial_commands/serial_commands_app.c"
                     "modules/utils/storage_commands/storage_commands_app.c"
                     "modules/utils/terminal/terminal_app.c"
                     "modules/utils/terminal/terminal_ansi.c"
                     "modules/utils/process/process_app.c"
                     "modules/utils/process/process_list.c"
                    "modules/utils/notify/notify_app.c"
                    "modules/notification_service/notification_service.c"
                     "modules/ir/ir_app.c"
                     "modules/ir/ir_tvbgone.c"
                     "modules/ir/ir_learn.c"
                    "modules/nrf24/nrf24_app.c"
                    "modules/rf/rf_app.c"
                    "modules/rf/rf_gui.c"
                    "modules/rf/rf_model.c"
                    "modules/rf/rf_sub.c"
                    "modules/rf/rf_views.c"
                    "modules/remote/remote_app.c"
                    "modules/remote/remote_file.c"
                    "modules/remote/remote_listen.c"
                    "modules/gps/gps_app.c"
                    "modules/gps/gps_tracker_app.c"
                    "modules/serialmon/serialmon_app.c"
                    "modules/signalmon/signalmon_app.c"
                    "modules/bparted/bparted_app.c"
                    "modules/bparted/bparted_cli.c"
                    "modules/bparted/bparted_gui.c"
                    "modules/bparted/bparted_common.c"
                    "modules/wifi/wifi_app.c"
                    "modules/wifi/wifi_app_common.c"
                    "modules/wifi/wifi_scan.c"
                    "modules/wifi/wifi_beacon.c"
                    "modules/speedtest/speedtest_app.c"
                    "modules/printers/printers_app.c"
                    "modules/printers/ipp.c"
                    "modules/printers/page_jpeg.c"
                    "modules/printers/image_preview.c"
                    ${BRUCE_NETWORK_SOURCES}
                    "modules/webui/webui_app.c"
                    "modules/webui/webui_http.c"
                    "modules/webui/webui_memory.c"
                    "modules/webui/webui_auth.c"
                    "modules/webui/webui_files.c"
                    "modules/webui/webui_system.c"
                    "modules/webui/webui_share.c"
                    "modules/privileged/app_settings/app_settings_app.c"
                    REQUIRES
                    args
                    ncurses
                    cjson
                    bt
                    esp_eth
                    esp_event
                    espcoredump
                    driver
                    esp_adc
                    esp_driver_gpio
                     esp_driver_i2c
                     esp_driver_i2s
                     esp_driver_ledc
                    esp_driver_rmt
                    esp_driver_spi
                    esp_driver_uart
                    esp_driver_usb_serial_jtag
                    esp_driver_sdspi
                    esp_http_client
                    esp_http_server
                    esp_lcd
                    esp_driver_ppa
                    esp_lcd_ili9341
                    esp_timer
                    esp_pm
                    esp_jpeg
                    lvgl
                    esp_hid
                     esp_mm
                     esp_netif
                     esp_partition
                     esp_wifi
                    fatfs
                    log
                    lwip
                    mbedtls
                     nvs_flash
                     spi_flash
                     littlefs
                     libjpeg-turbo
                     libpng
                     zlib
                     wolfssl
                     wolfssh
                     elf_loader
                     microtar
                     minizip
                     rtl_433
                     mquickjs
                     wasm-micro-runtime
                     esp_audio_simple_player
                    INCLUDE_DIRS
                    "."
                      PRIV_INCLUDE_DIRS
                      ".")

# USB host (core/usb/usb_host.c) and device modes (core/usb/usb_device.c) on
# targets with USB OTG.
# USB serial adapters (core/usb/usb_serial.c) and pendrives (core/usb/usb_drive.c)
# in Host mode too.
if(CONFIG_SOC_USB_OTG_SUPPORTED)
    target_link_libraries(${COMPONENT_LIB} PRIVATE idf::espressif__usb idf::esp_tinyusb
                          idf::espressif__usb_host_cdc_acm idf::espressif__usb_host_ch34x_vcp
                          idf::espressif__usb_host_cp210x_vcp idf::espressif__usb_host_ftdi_vcp
                          idf::espressif__usb_host_msc idf::espressif__usb_host_uac)

    # HAL channel accounting hooks the USB controller's channel allocation, endpoint configuration and release calls.
    target_sources(${COMPONENT_LIB} PRIVATE hal/hal_usb.c)
    target_link_libraries(${COMPONENT_LIB} PRIVATE idf::esp_hal_usb)
    target_link_options(${COMPONENT_LIB} INTERFACE
                        "LINKER:--wrap=usb_dwc_hal_chan_alloc"
                        "LINKER:--wrap=usb_dwc_hal_chan_set_ep_char"
                        "LINKER:--wrap=usb_dwc_hal_chan_free")
endif()

# Wi-Fi and Bluetooth through a coprocessor (hal/drivers/coprocessor/hosted.c) on
# targets without a radio, such as the ESP32-P4 (src/idf_component.yml).
if(CONFIG_ESP_HOSTED_ENABLED)
    # SDMMC too: the driver hands its SDIO slot to the coprocessor's flasher.
    target_link_libraries(${COMPONENT_LIB} PRIVATE idf::espressif__esp_hosted idf::esp_driver_sdmmc idf::sdmmc)
endif()
# hal/drivers/sd/sdmmc.c
if(CONFIG_SOC_SDMMC_HOST_SUPPORTED)
    target_link_libraries(${COMPONENT_LIB} PRIVATE idf::esp_driver_sdmmc)
endif()

# The board's HAL devices (src/hal/hal.h): boards/<id>/board.c, or none.
set(bruce_board_id "${CONFIG_BRUCE_BOARD_ID}")
if(NOT bruce_board_id)
    idf_build_get_property(bruce_board_id BRUCE_BOARD_ID)
endif()
set(bruce_board_file "${CMAKE_CURRENT_LIST_DIR}/../boards/${bruce_board_id}/board.c")
if(bruce_board_id AND EXISTS "${bruce_board_file}")
    target_sources(${COMPONENT_LIB} PRIVATE "${bruce_board_file}")
    set_source_files_properties("core/external_modules/external_config.c" PROPERTIES COMPILE_DEFINITIONS
                                "BRUCE_HAL_BOARD_ID=\"${bruce_board_id}\"")
else()
    target_sources(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/hal/board_none.c")
endif()

# Keep the firmware inside the T-Deck MAX's existing 3 MiB app partition.
if(bruce_board_id STREQUAL "lilygo-t-deck-max")
    idf_component_get_property(bruce_uac_lib espressif__usb_host_uac COMPONENT_LIB)
    target_compile_definitions(${bruce_uac_lib} PRIVATE CONFIG_COMPILER_OPTIMIZATION_CHECKS_SILENT=1 LOG_LOCAL_LEVEL=ESP_LOG_NONE)
endif()

target_link_options(${COMPONENT_LIB} INTERFACE
                    "LINKER:--wrap=jpeg_get_large"
                    "LINKER:--wrap=jpeg_open_backing_store"
                    # Diagnostics for the "task stack is sane" cache asserts;
                    # see core/process/process_stack_guard.c.
                    "LINKER:--wrap=spi_flash_disable_interrupts_caches_and_other_cpu"
                    "LINKER:-u,__wrap_spi_flash_disable_interrupts_caches_and_other_cpu"
                    "LINKER:-u,__muldi3")

# esp_cache_freeze_caches_disable_interrupts exists only on targets with
# SOC_CACHE_FREEZE_SUPPORTED (not plain esp32/esp32s2). Wrap it only there, to
# match the #if guard in core/process/process_stack_guard.c.
if(CONFIG_SOC_CACHE_FREEZE_SUPPORTED)
    target_link_options(${COMPONENT_LIB} INTERFACE
                        "LINKER:--wrap=esp_cache_freeze_caches_disable_interrupts"
                        "LINKER:-u,__wrap_esp_cache_freeze_caches_disable_interrupts")
endif()

# Bruce's lwIP hooks (core/network/bruce_lwip_hooks.h): every file that includes
# lwIP's options sees them, lwIP's own included.
idf_component_get_property(bruce_lwip_lib lwip COMPONENT_LIB)
target_compile_definitions(${bruce_lwip_lib} PUBLIC "ESP_IDF_LWIP_HOOK_FILENAME=\"bruce_lwip_hooks.h\"")
target_include_directories(${bruce_lwip_lib} PUBLIC "${CMAKE_CURRENT_LIST_DIR}/core/network")

# wolfSSH/wolfSSL build fixups for this ESP-IDF v6 / PSRAM-less / software-crypto
# configuration; see components/wolfssl_esp_patches/patch_wolfssl_esp_idf6.cmake
# for the four upstream bugs this patches, and sdkconfig.defaults for the
# CONFIG_ESP_WOLFSSL_* options this build relies on.
set(WOLFSSL_COMPONENT_DIR "${CMAKE_CURRENT_LIST_DIR}/../managed_components/wolfssl__wolfssl")
include("${CMAKE_CURRENT_LIST_DIR}/../components/wolfssl_esp_patches/patch_wolfssl_esp_idf6.cmake")

idf_component_get_property(bruce_wolfssl_lib wolfssl__wolfssl COMPONENT_LIB)
# Kconfig's CONFIG_ESP_WOLFSSL_NO_ESP32_CRYPT only takes effect if
# esp32-crypt.h is processed before wolfssl/wolfcrypt/settings.h derives
# WOLFSSL_ESP32_CRYPT from it; settings.h is included first in the normal
# header chain, so force esp32-crypt.h in ahead of everything via -include.
target_compile_options(${bruce_wolfssl_lib} PRIVATE
    -include "${WOLFSSL_COMPONENT_DIR}/wolfssl/wolfcrypt/port/Espressif/esp32-crypt.h")
# wolfSSH calls wc_SSH_KDF(), only compiled into wolfssl when this is defined.
target_compile_definitions(${bruce_wolfssl_lib} PUBLIC WOLFSSL_WOLFSSH WOLFSSL_ED25519_STREAMING_VERIFY)

# wolfSSL's small Curve25519/Ed25519 (52 KB less flash), over ten times slower:
# core/ssh/curve25519_fast.c runs these calls in the curve25519 library when it
# is in /lib. PUBLIC, as it changes wolfSSL's types. Not on RISC-V, for which
# tools/build_libs.py can't build libraries.
if(CONFIG_IDF_TARGET_ARCH_XTENSA)
    target_compile_definitions(${bruce_wolfssl_lib} PUBLIC CURVED25519_SMALL)
    target_link_options(${COMPONENT_LIB} INTERFACE
                        "LINKER:--wrap=curve25519"
                        "LINKER:--wrap=ge_scalarmult_base"
                        "LINKER:--wrap=ge_frombytes_negate_vartime"
                        "LINKER:--wrap=ge_double_scalarmult_vartime"
                        "LINKER:--wrap=ge_tobytes")
endif()

# wolfSSH's PTY/terminal support (pty-req + shell channel, requested together
# via wolfSSH_SetChannelType(..., WOLFSSH_SESSION_TERMINAL, ...) in
# src/core/ssh/ssh.c) is compiled out unless this is defined. It is further
# gated by `!defined(NO_FILESYSTEM)` upstream (NO_FILESYSTEM is unconditionally
# set for this board in wolfssl__wolfssl's user_settings.h); see
# patch_wolfssh_esp_idf6.cmake for why that half of the guard is dropped.
# NO_TERMIOS skips wolfSSH's CreateMode() branch that mirrors the *local*
# client's tcgetattr(STDIN_FILENO, ...) terminal settings to the server --
# meaningless on a board with no attached host tty -- in favor of its fallback
# fixed-baud-rate mode string.
set(WOLFSSH_COMPONENT_DIR "${CMAKE_CURRENT_LIST_DIR}/../managed_components/wolfssl__wolfssh")
include("${CMAKE_CURRENT_LIST_DIR}/../components/wolfssl_esp_patches/patch_wolfssh_esp_idf6.cmake")

idf_component_get_property(bruce_wolfssh_lib wolfssl__wolfssh COMPONENT_LIB)
if(CONFIG_SPIRAM)
    target_compile_options(${bruce_wolfssh_lib} PRIVATE
        -include "${CMAKE_CURRENT_LIST_DIR}/../components/wolfssl_esp_patches/wolfssh_heap.h")
endif()
# wolfSSH's SFTP client (src/wolfsftp.c) is entirely `#ifdef WOLFSSH_SFTP`;
# needed for the read-only SFTP browsing in modules/ssh/ssh_sftp_app.c
# (via ssh__sftp_* in src/core/ssh/ssh.c).
target_compile_definitions(${bruce_wolfssh_lib} PRIVATE WOLFSSH_TERM NO_TERMIOS WOLFSSH_SFTP WOLFSSL_ED25519_STREAMING_VERIFY)

# wolfSSH's default per-channel flow-control window (DEFAULT_WINDOW_SZ,
# wolfssh/internal.h) is 128KB, allocated as a single WMALLOC() in ChannelNew()
# -- far larger than this PSRAM-less board's largest free heap block
# (~72KB even with ~120KB total free), so channel creation reliably fails
# with a memory allocation error right after a successful authenticate. Same
# class of problem as MAX_SSH_PACKET_LEN in the old libssh2 backend. 2000 is
# the value wolfSSL's own Espressif user_settings.h template recommends for
# embedded targets (see the ESP_ENABLE_WOLFSSH block there); we set it
# directly rather than opting into that whole Kconfig-gated block.
target_compile_definitions(${bruce_wolfssh_lib} PRIVATE DEFAULT_WINDOW_SZ=2000)

# This component's own sources (core/ssh/ssh.c) include wolfssh/wolfssl headers
# directly and must take the WOLFSSL_USER_SETTINGS_DIR path rather than
# expecting a ./configure-generated wolfssl/options.h that this managed
# component packaging never produces.
target_compile_definitions(${COMPONENT_LIB} PRIVATE WOLFSSL_USER_SETTINGS)

target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../embedded_resources/data/mac_vendors.bin" BINARY)

# Each module-local embedded_resources.h (e.g. modules/webui/, modules/
# bruce_launcher/) is generated from tools/generate_embedded_resources.py's
# RESOURCES list -- a plain Python list of (source file under
# embedded_resources/, header it belongs in, gzip?) tuples. Adding or
# changing an embedded resource is a one-line edit to that list; this file
# never needs to change for it. The header/source paths below are queried
# from the script itself (--print-headers/--print-sources) rather than
# duplicated here, so they can't drift out of sync with RESOURCES.
#
# The custom command only reruns when the script or one of the listed
# source files is actually newer than the header it produces (ordinary
# add_custom_command OUTPUT/DEPENDS tracking -- not on every build), and the
# script additionally skips the write when a header's content would be
# byte-identical, so its mtime -- and anything that would recompile because
# of it -- stays untouched.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(BRUCE_EMBEDDED_RESOURCES_SCRIPT "${CMAKE_CURRENT_LIST_DIR}/../tools/generate_embedded_resources.py")
execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${BRUCE_EMBEDDED_RESOURCES_SCRIPT}" --print-headers
    OUTPUT_VARIABLE BRUCE_EMBEDDED_RESOURCES_HEADERS
    OUTPUT_STRIP_TRAILING_WHITESPACE
    COMMAND_ERROR_IS_FATAL ANY)
execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${BRUCE_EMBEDDED_RESOURCES_SCRIPT}" --print-sources
    OUTPUT_VARIABLE BRUCE_EMBEDDED_RESOURCES_SOURCES
    OUTPUT_STRIP_TRAILING_WHITESPACE
    COMMAND_ERROR_IS_FATAL ANY)
string(REPLACE "\n" ";" BRUCE_EMBEDDED_RESOURCES_HEADERS "${BRUCE_EMBEDDED_RESOURCES_HEADERS}")
string(REPLACE "\n" ";" BRUCE_EMBEDDED_RESOURCES_SOURCES "${BRUCE_EMBEDDED_RESOURCES_SOURCES}")
add_custom_command(
    OUTPUT ${BRUCE_EMBEDDED_RESOURCES_HEADERS}
    COMMAND "${Python3_EXECUTABLE}" "${BRUCE_EMBEDDED_RESOURCES_SCRIPT}"
    DEPENDS ${BRUCE_EMBEDDED_RESOURCES_SOURCES}
    COMMENT "Generating embedded_resources.h headers"
    VERBATIM)
add_custom_target(bruce_embedded_resources DEPENDS ${BRUCE_EMBEDDED_RESOURCES_HEADERS})
add_dependencies(${COMPONENT_LIB} bruce_embedded_resources)

# The ELF loader exports LVGL's public API (core_sdk/lvgl.h): every lv_*
# declaration lv_conf.h enables, listed from lvgl.h at build time so the list
# always matches the configuration.
idf_build_get_property(bruce_python PYTHON)
idf_component_get_property(bruce_lvgl_dir lvgl__lvgl COMPONENT_DIR)
set(BRUCE_LVGL_CONF_DIR "${CMAKE_CURRENT_LIST_DIR}/core_sdk/lvgl")
set(BRUCE_LVGL_API "${CMAKE_CURRENT_BINARY_DIR}/lvgl_api.h")
set(BRUCE_LVGL_EXPORTS "${CMAKE_CURRENT_BINARY_DIR}/lvgl_exports.inc")
add_custom_command(
    OUTPUT ${BRUCE_LVGL_EXPORTS}
    COMMAND ${CMAKE_C_COMPILER} -E -P -DLV_KCONFIG_IGNORE -I${BRUCE_LVGL_CONF_DIR} -I${bruce_lvgl_dir}
            ${bruce_lvgl_dir}/lvgl.h -o ${BRUCE_LVGL_API}
    COMMAND ${bruce_python} ${CMAKE_CURRENT_LIST_DIR}/../tools/gen_lvgl_exports.py ${BRUCE_LVGL_API}
            ${BRUCE_LVGL_EXPORTS}
    DEPENDS ${BRUCE_LVGL_CONF_DIR}/lv_conf.h ${CMAKE_CURRENT_LIST_DIR}/../tools/gen_lvgl_exports.py
    COMMENT "Listing LVGL exports"
    VERBATIM)
add_custom_target(bruce_lvgl_exports DEPENDS ${BRUCE_LVGL_EXPORTS})
add_dependencies(${COMPONENT_LIB} bruce_lvgl_exports)
target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

# The SDK check targets below are plain CMake targets, outside the global
# options the root CMakeLists.txt gives components.
idf_component_get_property(bruce_lvgl_lib lvgl__lvgl COMPONENT_LIB)
function(bruce_use_lvgl target)
    target_link_libraries(${target} PRIVATE ${bruce_lvgl_lib})
    target_include_directories(${target} PRIVATE "${BRUCE_LVGL_CONF_DIR}")
    target_compile_definitions(${target} PRIVATE LV_KCONFIG_IGNORE)
endfunction()

set_source_files_properties(${BRUCE_SELFTEST_SOURCES} PROPERTIES
                            COMPILE_OPTIONS
                            "-include;${CMAKE_CURRENT_LIST_DIR}/modules/selftest/selftest_output.h")

# These compile the real built-in module sources against the exported
# core_sdk/ include namespace.  Built-in source must include only
# "core_sdk/..." headers; Core-private includes are rejected by source review.
add_library(bruce_sdk_builtin_launcher_check OBJECT
            "modules/bruce_launcher/bruce_launcher_app.c"
            "modules/bruce_launcher/bruce_launcher_config.c"
            "modules/bruce_launcher/bruce_launcher_icons.c"
            "modules/bruce_launcher/bruce_launcher_menu.c"
            "modules/bruce_launcher/bruce_launcher_menu_editor.c")
add_dependencies(bruce_sdk_builtin_launcher_check bruce_embedded_resources)
target_include_directories(bruce_sdk_builtin_launcher_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/bruce_launcher"
                           "${CMAKE_CURRENT_LIST_DIR}/../managed_components/espressif__cjson/cJSON")
# The launcher module legitimately uses the third-party espressif/cjson
# component API; the core_sdk-only check is about rejecting Core-private headers,
# not component dependencies.

add_library(bruce_sdk_builtin_bnu_check OBJECT
            "modules/bnu/bnu_app.c"
            "modules/bnu/bnu_fs_app.c"
            "modules/bnu/bnu_disk_app.c"
            "modules/bnu/bnu_sys_app.c"
            "modules/bnu/bnu_net_app.c"
            "modules/bnu/bnu_pager_app.c"
            "modules/bnu/bnu_hash_app.c"
            "modules/bnu/bnu_grep_app.c"
            "modules/bnu/bnu_sed_app.c"
            "modules/bnu/bnu_wc_app.c"
            "modules/bnu/bnu_text_app.c"
            "modules/bnu/bnu_xxd_app.c"
            "modules/bnu/bnu_clipboard_app.c")
target_sources(bruce_sdk_builtin_bnu_check PRIVATE "modules/bnu/bnu_memorydump_app.c")
target_sources(bruce_sdk_builtin_bnu_check PRIVATE "modules/bnu/bnu_compress_app.c" "modules/bnu/bnu_archive_app.c")
target_include_directories(bruce_sdk_builtin_bnu_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/bnu")

add_library(bruce_sdk_builtin_apps_check OBJECT "modules/apps/apps_app.c")
target_include_directories(bruce_sdk_builtin_apps_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/apps")

add_library(bruce_sdk_builtin_archive_check OBJECT "modules/archive/archive_app.c")
target_include_directories(bruce_sdk_builtin_archive_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/archive")

add_library(bruce_sdk_builtin_bootanimation_check OBJECT "modules/bootanimation/bootanimation_app.c")
target_include_directories(bruce_sdk_builtin_bootanimation_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/bootanimation")

add_library(bruce_sdk_builtin_input_check OBJECT
           "modules/input/input_app.c"
           "modules/input/input_buttons.c"
           "modules/input/input_encoder.c"
           "modules/input/input_hotkey.c"
           "modules/input/input_keyboard.c"
           "modules/input/input_touch.c")
target_include_directories(bruce_sdk_builtin_input_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/input")
# Buttons, keypad and encoder come from the board's HAL devices (src/hal),
# touch from core_sdk/pubsub.h.
target_link_libraries(bruce_sdk_builtin_input_check PRIVATE idf::freertos idf::log)

add_library(bruce_sdk_builtin_clock_check OBJECT
            "modules/clock/clock_app.c"
            "modules/clock/clock_gui.c"
            "modules/clock/clock_model.c"
            "modules/clock/clock_overlay.c"
            "modules/clock/clock_screens.c")
target_include_directories(bruce_sdk_builtin_clock_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/clock")
bruce_use_lvgl(bruce_sdk_builtin_clock_check)

add_library(bruce_sdk_builtin_config_check OBJECT "modules/config/config_app.c")
target_include_directories(bruce_sdk_builtin_config_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/config")

add_library(bruce_sdk_builtin_extmod_check OBJECT "modules/extmod/extmod_app.c"
    "modules/extmod/extmod_devices.c" "modules/extmod/extmod_ports.c" "modules/extmod/extmod_i2c.c"
    "modules/extmod/extmod_audio.c")
target_include_directories(bruce_sdk_builtin_extmod_check PRIVATE "${CMAKE_CURRENT_LIST_DIR}")

add_library(bruce_sdk_builtin_speedtest_check OBJECT "modules/speedtest/speedtest_app.c")
target_include_directories(bruce_sdk_builtin_speedtest_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/speedtest")
bruce_use_lvgl(bruce_sdk_builtin_speedtest_check)

add_library(bruce_sdk_builtin_network_check OBJECT ${BRUCE_NETWORK_SOURCES})
target_include_directories(bruce_sdk_builtin_network_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/network")

add_library(bruce_sdk_builtin_wifi_check OBJECT
           "modules/wifi/wifi_app.c"
           "modules/wifi/wifi_app_common.c"
           "modules/wifi/wifi_scan.c"
           "modules/wifi/wifi_beacon.c")
target_include_directories(bruce_sdk_builtin_wifi_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/wifi")

add_library(bruce_sdk_builtin_webui_check OBJECT
           "modules/webui/webui_app.c"
           "modules/webui/webui_http.c"
           "modules/webui/webui_memory.c"
           "modules/webui/webui_auth.c"
           "modules/webui/webui_files.c"
           "modules/webui/webui_system.c"
           "modules/webui/webui_share.c")
add_dependencies(bruce_sdk_builtin_webui_check bruce_embedded_resources)
target_include_directories(bruce_sdk_builtin_webui_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/webui")

add_library(bruce_sdk_builtin_bluetooth_check OBJECT "modules/bluetooth/bluetooth_app.c"
            "modules/bluetooth/bluetooth_beacon.c"
            "modules/bluetooth/idasen.c"
            "modules/bluetooth/bluetooth_explorer.c")
target_include_directories(bruce_sdk_builtin_bluetooth_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/bluetooth")

add_library(bruce_sdk_builtin_bluetooth_hid_host_check OBJECT "modules/bluetooth_hid_host/bluetooth_hid_host_app.c")
target_include_directories(bruce_sdk_builtin_bluetooth_hid_host_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/bluetooth_hid_host")

add_library(bruce_sdk_builtin_ir_check OBJECT
            "modules/ir/ir_app.c"
            "modules/ir/ir_tvbgone.c"
            "modules/ir/ir_learn.c")
target_include_directories(bruce_sdk_builtin_ir_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/ir")

add_library(bruce_sdk_builtin_nrf24_check OBJECT "modules/nrf24/nrf24_app.c")
target_include_directories(bruce_sdk_builtin_nrf24_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/nrf24")

add_library(bruce_sdk_builtin_rf_check OBJECT
            "modules/rf/rf_app.c"
            "modules/rf/rf_gui.c"
            "modules/rf/rf_model.c"
            "modules/rf/rf_sub.c"
            "modules/rf/rf_views.c")
target_include_directories(bruce_sdk_builtin_rf_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/rf")
bruce_use_lvgl(bruce_sdk_builtin_rf_check)

add_library(bruce_sdk_builtin_remote_check OBJECT
            "modules/remote/remote_app.c"
            "modules/remote/remote_file.c"
            "modules/remote/remote_listen.c")
target_include_directories(bruce_sdk_builtin_remote_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/remote")

add_library(bruce_sdk_builtin_gps_check OBJECT "modules/gps/gps_app.c" "modules/gps/gps_tracker_app.c")
target_include_directories(bruce_sdk_builtin_gps_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/gps")

add_library(bruce_sdk_builtin_serialmon_check OBJECT "modules/serialmon/serialmon_app.c")
target_include_directories(bruce_sdk_builtin_serialmon_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/serialmon")

add_library(bruce_sdk_builtin_bparted_check OBJECT
            "modules/bparted/bparted_app.c"
            "modules/bparted/bparted_cli.c"
            "modules/bparted/bparted_gui.c"
            "modules/bparted/bparted_common.c")
target_include_directories(bruce_sdk_builtin_bparted_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/bparted")

add_library(bruce_sdk_builtin_filemanager_check OBJECT
            "modules/filemanager/filemanager_app.c"
            "modules/filemanager/filemanager_actions.c"
            "modules/filemanager/filemanager_clipboard.c"
            "modules/filemanager/filemanager_network.c"
            "modules/filemanager/filemanager_pathicons.c")
add_dependencies(bruce_sdk_builtin_filemanager_check bruce_embedded_resources)
target_include_directories(bruce_sdk_builtin_filemanager_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/filemanager"
                           "${CMAKE_CURRENT_LIST_DIR}/../managed_components/espressif__cjson/cJSON")
# filemanager_network.c legitimately uses the third-party espressif/cjson
# component API (same as the launcher/system_menu checks above); the
# core_sdk-only check is about rejecting Core-private headers, not component
# dependencies.

add_library(bruce_sdk_builtin_browser_check OBJECT
            "modules/browser/browser_app.c"
            "modules/browser/browser_css.c"
            "modules/browser/browser_debug.c"
            "modules/browser/browser_document.c"
            "modules/browser/browser_history.c"
            "modules/browser/browser_image_cache.c"
            "modules/browser/browser_layout.c"
            "modules/browser/browser_page.c"
            "modules/browser/browser_render.c"
            "modules/browser/browser_store.c"
            "modules/browser/browser_download.c"
            "modules/browser/browser_style.c")
target_include_directories(bruce_sdk_builtin_browser_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/browser"
                           "${CMAKE_CURRENT_LIST_DIR}/../managed_components/espressif__cjson/cJSON")

add_library(bruce_sdk_builtin_image_loader_check OBJECT "modules/loaders/image/image_loader_app.c")
target_include_directories(bruce_sdk_builtin_image_loader_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/loaders/image")

add_library(bruce_sdk_builtin_text_check OBJECT "modules/text/text_app.c")
target_include_directories(bruce_sdk_builtin_text_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/text")

add_library(bruce_sdk_builtin_utils_launcher_check OBJECT "modules/utils/launcher/launcher_app.c")
target_include_directories(bruce_sdk_builtin_utils_launcher_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/utils/launcher")

add_library(bruce_sdk_builtin_utils_man_check OBJECT "modules/utils/man/man_app.c")
target_include_directories(bruce_sdk_builtin_utils_man_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/utils/man")

add_library(bruce_sdk_builtin_utils_terminal_check OBJECT
            "modules/utils/terminal/terminal_app.c"
            "modules/utils/terminal/terminal_ansi.c")
target_include_directories(bruce_sdk_builtin_utils_terminal_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/utils/terminal")

add_library(bruce_sdk_builtin_utils_process_check OBJECT
            "modules/utils/process/process_app.c"
            "modules/utils/process/process_list.c")
target_include_directories(bruce_sdk_builtin_utils_process_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/utils/process")

add_library(bruce_sdk_builtin_utils_serial_commands_check OBJECT
            "modules/utils/serial_commands/serial_commands_app.c")
target_include_directories(bruce_sdk_builtin_utils_serial_commands_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/utils/serial_commands")

add_library(bruce_sdk_builtin_utils_storage_commands_check OBJECT
            "modules/utils/storage_commands/storage_commands_app.c")
target_include_directories(bruce_sdk_builtin_utils_storage_commands_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/utils/storage_commands")

add_library(bruce_sdk_builtin_shell_check OBJECT
            "modules/shell/shell_app.c"
            "modules/shell/shell_arith.c"
            "modules/shell/shell_array.c"
            "modules/shell/shell_condition.c"
            "modules/shell/shell_compound.c"
            "modules/shell/shell_brace.c"
            "modules/shell/shell_console.c"
            "modules/shell/shell_glob.c"
            "modules/shell/shell_history.c"
            "modules/shell/shell_line_editor.c"
            "modules/shell/shell_parser.c"
            "modules/shell/shell_executor.c"
            "modules/shell/shell_builtins.c"
            "modules/shell/shell_jobs.c")
target_include_directories(bruce_sdk_builtin_shell_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/shell")

add_library(bruce_sdk_builtin_notification_check OBJECT "modules/utils/notify/notify_app.c")
target_include_directories(bruce_sdk_builtin_notification_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/utils/notify")

add_library(bruce_sdk_builtin_notification_service_check OBJECT
            "modules/notification_service/notification_service.c")
target_include_directories(bruce_sdk_builtin_notification_service_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/notification_service")

add_library(bruce_sdk_builtin_nc_check OBJECT "modules/nc/nc_app.c")
target_include_directories(bruce_sdk_builtin_nc_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/nc")

add_library(bruce_sdk_builtin_ffplay_check OBJECT "modules/ffplay/ffplay_app.c")
target_include_directories(bruce_sdk_builtin_ffplay_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/ffplay")

add_library(bruce_sdk_builtin_player_check OBJECT "modules/player/player_app.c")
target_include_directories(bruce_sdk_builtin_player_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/player")

add_library(bruce_sdk_builtin_recorder_check OBJECT
            "modules/recorder/recorder_app.c"
            "modules/recorder/recorder_spectrum.c"
            "modules/recorder/recorder_take.c")
target_include_directories(bruce_sdk_builtin_recorder_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/recorder")

add_library(bruce_sdk_builtin_input_bridge_check OBJECT "modules/input_bridge/input_bridge_app.c")
target_include_directories(bruce_sdk_builtin_input_bridge_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/input_bridge")

add_library(bruce_sdk_builtin_nmap_check OBJECT "modules/nmap/nmap_app.c")
target_include_directories(bruce_sdk_builtin_nmap_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/nmap")

add_library(bruce_sdk_builtin_ssh_check OBJECT "modules/ssh/ssh_app.c")
target_include_directories(bruce_sdk_builtin_ssh_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/ssh")

add_library(bruce_sdk_builtin_ssh_sftp_check OBJECT "modules/ssh/ssh_sftp_app.c")
target_include_directories(bruce_sdk_builtin_ssh_sftp_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/ssh")

add_library(bruce_sdk_builtin_system_menu_check OBJECT "modules/system_menu/system_menu_app.c")
target_include_directories(bruce_sdk_builtin_system_menu_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/system_menu"
                           "${CMAKE_CURRENT_LIST_DIR}/../managed_components/espressif__cjson/cJSON")

add_library(bruce_sdk_builtin_elf_loader_check OBJECT
            "modules/loaders/elf/elf_loader_app.c"
            "modules/loaders/elf/elf_loader_sdk_symbols.c")
target_include_directories(bruce_sdk_builtin_elf_loader_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/loaders/elf"
                           "${CMAKE_CURRENT_LIST_DIR}/../components/elf_loader/include")
# The ELF loader module legitimately uses the third-party espressif/elf_loader
# component API; the core_sdk-only check is about rejecting Core-private headers,
# not component dependencies.
target_link_libraries(bruce_sdk_builtin_elf_loader_check PRIVATE elf_loader)
bruce_use_lvgl(bruce_sdk_builtin_elf_loader_check)
target_include_directories(bruce_sdk_builtin_elf_loader_check PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
add_dependencies(bruce_sdk_builtin_elf_loader_check bruce_lvgl_exports)

add_library(bruce_sdk_builtin_js_loader_check OBJECT
            "modules/loaders/js/audio_js.c"
            "modules/loaders/js/dialog_js.c"
            "modules/loaders/js/display_js.c"
            "modules/loaders/js/icon_js.c"
            "modules/loaders/js/js_source.c"
            "modules/loaders/js/js_stdlib.c"
            "modules/loaders/js/keyboard_js.c"
            "modules/loaders/js/ir_js.c"
            "modules/loaders/js/notification_js.c"
            "modules/loaders/js/js_loader_app.c"
            "modules/loaders/js/runtime_js.c"
            "modules/loaders/js/serial_js.c"
            "modules/loaders/js/storage_js.c"
            "modules/loaders/js/bluetooth_js.c"
            "modules/loaders/js/wifi_js.c")
target_include_directories(bruce_sdk_builtin_js_loader_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/loaders/js"
                           "${CMAKE_CURRENT_LIST_DIR}/../components/mquickjs")
target_link_libraries(bruce_sdk_builtin_js_loader_check PRIVATE mquickjs)
# The JS loader check target includes the generated mquickjs stdlib header,
# so make sure the generator runs before it is compiled.
add_dependencies(bruce_sdk_builtin_js_loader_check mquickjs_generate_stdlib)

add_library(bruce_sdk_builtin_wasm_loader_check OBJECT
             "modules/loaders/wasm/wasm_loader_app.c"
             "modules/loaders/wasm/wasm_bruce_host_adapter.c")
idf_component_get_property(wasm_micro_runtime_dir wasm-micro-runtime COMPONENT_DIR)
target_include_directories(bruce_sdk_builtin_wasm_loader_check PRIVATE
                           "${CMAKE_CURRENT_LIST_DIR}"
                           "${CMAKE_CURRENT_LIST_DIR}/modules/loaders/wasm"
                           "${wasm_micro_runtime_dir}/core/iwasm/include")
target_link_libraries(bruce_sdk_builtin_wasm_loader_check PRIVATE wasm-micro-runtime)

set(BRUCE_ARGS_SDK_CHECK_TARGETS
    bruce_sdk_builtin_apps_check
    bruce_sdk_builtin_archive_check
    bruce_sdk_builtin_bnu_check
    bruce_sdk_builtin_clock_check
    bruce_sdk_builtin_config_check
    bruce_sdk_builtin_extmod_check
    bruce_sdk_builtin_speedtest_check
    bruce_sdk_builtin_network_check
    bruce_sdk_builtin_launcher_check
    bruce_sdk_builtin_wifi_check
    bruce_sdk_builtin_webui_check
    bruce_sdk_builtin_bluetooth_check
    bruce_sdk_builtin_bluetooth_hid_host_check
    bruce_sdk_builtin_ir_check
    bruce_sdk_builtin_nrf24_check
    bruce_sdk_builtin_rf_check
    bruce_sdk_builtin_gps_check
    bruce_sdk_builtin_serialmon_check
    bruce_sdk_builtin_bparted_check
    bruce_sdk_builtin_browser_check
    bruce_sdk_builtin_image_loader_check
    bruce_sdk_builtin_text_check
    bruce_sdk_builtin_utils_man_check
    bruce_sdk_builtin_utils_process_check
    bruce_sdk_builtin_utils_storage_commands_check
    bruce_sdk_builtin_utils_terminal_check
    bruce_sdk_builtin_shell_check
    bruce_sdk_builtin_notification_check
    bruce_sdk_builtin_nc_check
    bruce_sdk_builtin_nmap_check
    bruce_sdk_builtin_player_check
    bruce_sdk_builtin_recorder_check
    bruce_sdk_builtin_input_bridge_check
    bruce_sdk_builtin_ssh_check
    bruce_sdk_builtin_ssh_sftp_check
    bruce_sdk_builtin_system_menu_check
    bruce_sdk_builtin_elf_loader_check
    bruce_sdk_builtin_js_loader_check
    bruce_sdk_builtin_wasm_loader_check)
foreach(target IN LISTS BRUCE_ARGS_SDK_CHECK_TARGETS)
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../components/args")
endforeach()

# modules/selftest, modules/device_bus, and modules/privileged/* are
# intentionally NOT added to the core_sdk-only compile check above.
# - selftest is explicitly permitted to include Core-private headers and call
#   FreeRTOS/ESP-IDF directly (see selftest.h and migration_plan.md) so it can
#   validate Core's private internals.
# - device_bus polls the board's touch, battery and charger HAL devices
#   (src/hal) and hands their readings to Core.
# - modules/privileged/app_settings reads/writes /config/permissions.json
#   directly via core/storage/storage.h's storage__read_file()/
#   storage__write_file_atomic(); that path is unconditionally refused by the
#   public core_sdk/storage.h storage__open()/storage__list() (see
#   storage__is_protected_path() in core/storage/storage.c), so a permissions
#   management UI has no core_sdk-only way to enumerate saved decisions. Any
#   future modules/privileged/* module inherits the same Core-private
#   exemption for the same class of reason - a built-in that legitimately
#   needs to see something the public SDK deliberately hides from apps.

# Libraries for /lib (core/lib), built into <build>/lib: the audio codecs
# (core/audio/audio_codec_lib.h) from esp_audio_codec's prebuilt archive, and
# the ones below from archives compiled here.
# tools/build_libs.py links with Xtensa options.
if(CONFIG_IDF_TARGET_ARCH_XTENSA)
    idf_build_get_property(bruce_python PYTHON)
    idf_build_get_property(bruce_build_dir BUILD_DIR)
    idf_build_get_property(bruce_target IDF_TARGET)
    idf_component_get_property(bruce_audio_codec_dir espressif__esp_audio_codec COMPONENT_DIR)
    # The usb_storage library (USB Drive, MTP) on targets with USB OTG, from
    # components/usb_storage_lib's archive, which the firmware never links.
    set(bruce_usb_storage_args "")
    if(CONFIG_SOC_USB_OTG_SUPPORTED)
        idf_component_get_property(bruce_usb_storage_lib usb_storage_lib COMPONENT_LIB)
        set(bruce_usb_storage_args --usb-archive $<TARGET_FILE:${bruce_usb_storage_lib}>)
    endif()
    # The curve25519 library (core/ssh/curve25519_lib.h): wolfSSL's fast
    # version, compiled like wolfSSL itself but without CURVED25519_SMALL.
    add_library(bruce_curve25519_lib STATIC EXCLUDE_FROM_ALL
                "core/ssh/curve25519_lib.c"
                "${WOLFSSL_COMPONENT_DIR}/wolfcrypt/src/fe_operations.c"
                "${WOLFSSL_COMPONENT_DIR}/wolfcrypt/src/ge_operations.c")
    target_include_directories(bruce_curve25519_lib PRIVATE
                               "$<TARGET_PROPERTY:${bruce_wolfssl_lib},INCLUDE_DIRECTORIES>")
    target_compile_definitions(bruce_curve25519_lib PRIVATE WOLFSSL_USER_SETTINGS
        "$<FILTER:$<TARGET_PROPERTY:${bruce_wolfssl_lib},COMPILE_DEFINITIONS>,EXCLUDE,^CURVED25519_SMALL$>")
    target_compile_options(bruce_curve25519_lib PRIVATE
                           "$<TARGET_PROPERTY:${bruce_wolfssl_lib},COMPILE_OPTIONS>")
    # Puts the function table in .data.rel.ro: a library loaded into swap can't
    # relocate .rodata.
    set_source_files_properties("core/ssh/curve25519_lib.c" PROPERTIES COMPILE_OPTIONS "-fPIC")
    add_dependencies(bruce_curve25519_lib ${bruce_wolfssl_lib})
    add_custom_target(bruce_libs ALL
        COMMAND ${bruce_python} ${CMAKE_CURRENT_LIST_DIR}/../tools/build_libs.py
                --cc ${CMAKE_C_COMPILER}
                --codec-dir ${bruce_audio_codec_dir}
                --target ${bruce_target}
                --include ${CMAKE_CURRENT_LIST_DIR}/core/audio
                --symbols ${CMAKE_CURRENT_LIST_DIR}/core/lib/lib_symbols.c
                --out ${bruce_build_dir}/lib
                --curve25519-archive $<TARGET_FILE:bruce_curve25519_lib>
                ${bruce_usb_storage_args}
        BYPRODUCTS ${bruce_build_dir}/lib/audio_g711_${bruce_target}.so
                   ${bruce_build_dir}/lib/curve25519_${bruce_target}.so
        VERBATIM)
    add_dependencies(bruce_libs bruce_curve25519_lib)
    if(CONFIG_SOC_USB_OTG_SUPPORTED)
        add_dependencies(bruce_libs ${bruce_usb_storage_lib})
    endif()
    # QEMU selftest loads real libraries, embedded: the small G.711 one and curve25519.
    if(CONFIG_BRUCE_QEMU_TEST_MODE)
        target_add_binary_data(${COMPONENT_LIB} ${bruce_build_dir}/lib/audio_g711_${bruce_target}.so BINARY
                               RENAME_TO selftest_g711_lib DEPENDS bruce_libs)
        target_add_binary_data(${COMPONENT_LIB} ${bruce_build_dir}/lib/curve25519_${bruce_target}.so BINARY
                               RENAME_TO selftest_curve25519_lib DEPENDS bruce_libs)
    endif()
endif()
