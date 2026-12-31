# The usb_storage library for /lib: USB Drive (MSC) and MTP from the vendored
# esp_tinyusb, compiled here with BRUCE_USB_STORAGE_LIB (which turns them on
# in its tusb_config.h) instead of into the firmware. Nothing in the firmware
# references this archive, so none of it is linked there; tools/build_libs.py
# turns it into /lib/usb_storage_<target>.so (see src/core/usb/usb_storage_lib.h).
#
# BruceOS: this library pulls in TinyUSB (esp_tinyusb) sources, so it only
# builds on USB-OTG targets. It lives in components/ and the project sets no
# COMPONENTS list, so ESP-IDF would otherwise compile it on every target.
# Register an empty component on non-OTG targets (gating on the target name,
# matching src/idf_component.yml's OTG rule; Kconfig isn't evaluated yet here).
idf_build_get_property(bruce_target IDF_TARGET)
set(bruce_otg_targets esp32s2 esp32s3 esp32p4)
if(NOT bruce_target IN_LIST bruce_otg_targets)
    idf_component_register()
    return()
endif()

set(tusb "${CMAKE_CURRENT_LIST_DIR}/../esp_tinyusb")

set(srcs
    "usb_storage_lib.c"
    "${tusb}/tinyusb/src/class/msc/msc_device.c"
    "${tusb}/tinyusb_msc.c"
    "${tusb}/storage_spiflash.c"
    "${tusb}/tinyusb/src/class/mtp/mtp_device.c"
    "${tusb}/mtp/tinyusb_mtp.c"
    "${tusb}/mtp/tinyusb_mtp_codec.c"
    "${tusb}/mtp/tinyusb_mtp_object_store.c"
    "${tusb}/mtp/tinyusb_mtp_operations.c"
    "${tusb}/mtp/tinyusb_mtp_properties.c"
    "${tusb}/mtp/tinyusb_mtp_read.c"
    "${tusb}/mtp/tinyusb_mtp_transfer.c"
    "${tusb}/mtp/tinyusb_mtp_transport.c"
    "${tusb}/mtp/tinyusb_mtp_write.c")
if(CONFIG_SOC_SDMMC_HOST_SUPPORTED)
    list(APPEND srcs "${tusb}/storage_sdmmc.c")
endif()
set(IDF_VERSION "${IDF_VERSION_MAJOR}.${IDF_VERSION_MINOR}.${IDF_VERSION_PATCH}")
set(req esp_tinyusb fatfs vfs wear_levelling sdmmc)
if(IDF_VERSION VERSION_GREATER_EQUAL "6.0.4")
    list(APPEND srcs "${tusb}/storage_blockdev.c")
    list(APPEND req esp_blockdev)
endif()

idf_component_register(SRCS ${srcs}
                       PRIV_INCLUDE_DIRS "${tusb}/include_private" "${tusb}/tinyusb/src/device"
                                         "${CMAKE_CURRENT_LIST_DIR}/../../src/core/usb"
                       PRIV_REQUIRES ${req} esp_driver_sdmmc esp_hw_support)
target_compile_definitions(${COMPONENT_LIB} PRIVATE BRUCE_USB_STORAGE_LIB=1)
# errno through picolibc's __errno() (exported by core/lib/lib_symbols.c):
# the thread-local errno is an R_XTENSA_TLS_TPOFF import the ELF loader can't
# resolve in a library.
target_compile_definitions(${COMPONENT_LIB} PRIVATE __PICOLIBC_ERRNO_FUNCTION=__errno)
