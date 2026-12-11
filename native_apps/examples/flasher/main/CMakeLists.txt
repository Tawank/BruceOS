# esp-serial-flasher, fetched by the dependency manager, compiled into main:
# project_elf() keeps only libmain.a. Only what its SDIO protocol needs: the
# core, the SDIO protocol (with the serial commands it carries) and the flasher stubs of the chips it supports
# over SDIO (C5, C6, C61), not esp_stub_bundled.c, which names every stub.
set(ESF_DIR "${CMAKE_CURRENT_LIST_DIR}/../managed_components/espressif__esp-serial-flasher")
set(ESF_SOURCES
    "${ESF_DIR}/src/md5_hash.c"
    "${ESF_DIR}/src/esp_loader.c"
    "${ESF_DIR}/src/esp_targets.c"
    "${ESF_DIR}/src/protocol_serial.c"
    "${ESF_DIR}/src/protocol_sdio.c"
    "${ESF_DIR}/src/stubs/esp_stub_esp32c5.c"
    "${ESF_DIR}/src/stubs/esp_stub_esp32c6.c"
    "${ESF_DIR}/src/stubs/esp_stub_esp32c61.c")

idf_component_register(
    SRCS "main.c" "port.c" ${ESF_SOURCES}
    INCLUDE_DIRS "." "${ESF_DIR}/include" "${ESF_DIR}/private_include" "../../../include" "../../../../src")

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    SERIAL_FLASHER_LOG_LEVEL=2
    SERIAL_FLASHER_RESET_HOLD_TIME_MS=100
    SERIAL_FLASHER_BOOT_HOLD_TIME_MS=50
    SERIAL_FLASHER_WRITE_BLOCK_RETRIES=3
    SERIAL_FLASHER_RESET_INVERT=false
    SERIAL_FLASHER_BOOT_INVERT=false)
