#pragma once

/* Public SDK header for Bruce ELF applications.
 *
 * ELF apps are normal ESP-IDF projects that use project_elf() from the
 * espressif/elf_loader component.  They include this single header to get the
 * public Bruce Core API declarations and the BRUCE_APP_MANIFEST() macro.
 */

#include "core_sdk/app_config.h"   // IWYU pragma: export
#include "core_sdk/appdata.h"      // IWYU pragma: export
#include "core_sdk/app_runner.h"   // IWYU pragma: export
#include "core_sdk/archive.h"      // IWYU pragma: export
#include "core_sdk/args.h"         // IWYU pragma: export
#include "core_sdk/base64.h"       // IWYU pragma: export
#include "core_sdk/bluetooth.h"    // IWYU pragma: export
#include "core_sdk/bluetooth_hid_device.h" // IWYU pragma: export
#include "core_sdk/bluetooth_hid_host.h" // IWYU pragma: export
#include "core_sdk/cellular.h"     // IWYU pragma: export
#include "core_sdk/clipboard.h"    // IWYU pragma: export
#include "core_sdk/clock.h"        // IWYU pragma: export
#include "core_sdk/compress.h"     // IWYU pragma: export
#include "core_sdk/device.h"       // IWYU pragma: export
#include "core_sdk/dialog.h"       // IWYU pragma: export
#include "core_sdk/disk.h"         // IWYU pragma: export
#include "core_sdk/display.h"      // IWYU pragma: export
#include "core_sdk/environment.h"  // IWYU pragma: export
#include "core_sdk/filetype.h"     // IWYU pragma: export
#include "core_sdk/gpio.h"         // IWYU pragma: export
#include "core_sdk/gps.h"          // IWYU pragma: export
#include "core_sdk/haptic.h"       // IWYU pragma: export
#include "core_sdk/motion.h"       // IWYU pragma: export
#include "core_sdk/hash.h"         // IWYU pragma: export
#include "core_sdk/hid.h"          // IWYU pragma: export
#include "core_sdk/http.h"         // IWYU pragma: export
#include "core_sdk/i2c.h"          // IWYU pragma: export
#include "core_sdk/icon.h"         // IWYU pragma: export
#include "core_sdk/image.h"        // IWYU pragma: export
#include "core_sdk/input.h"        // IWYU pragma: export
#include "core_sdk/ext_mem_loader.h" // IWYU pragma: export
#include "core_sdk/ir.h"           // IWYU pragma: export
#include "core_sdk/manifest.h"     // IWYU pragma: export
#include "core_sdk/memory.h"       // IWYU pragma: export
#include "core_sdk/net.h"          // IWYU pragma: export
#include "core_sdk/notification.h" // IWYU pragma: export
#include "core_sdk/nrf24.h"        // IWYU pragma: export
#include "core_sdk/rf.h"           // IWYU pragma: export
#include "core_sdk/partition_manager.h" // IWYU pragma: export
#include "core_sdk/permission.h"   // IWYU pragma: export
#include "core_sdk/ssh.h"          // IWYU pragma: export
#include "core_sdk/process.h"      // IWYU pragma: export
#include "core_sdk/result.h"       // IWYU pragma: export
#include "core_sdk/runtime.h"      // IWYU pragma: export
#include "core_sdk/spi.h"          // IWYU pragma: export
#include "core_sdk/storage.h"      // IWYU pragma: export
#include "core_sdk/status_icon.h"  // IWYU pragma: export
#include "core_sdk/stdio.h"        // IWYU pragma: export
#include "core_sdk/tcp.h"          // IWYU pragma: export
#include "core_sdk/uart.h"         // IWYU pragma: export
#include "core_sdk/udp.h"          // IWYU pragma: export
#include "core_sdk/wifi.h"         // IWYU pragma: export

/* Embed the canonical manifest JSON in the non-loadable .bruce.manifest
 * section.  The JSON string must be valid UTF-8 and contain the required
 * appName, appIcon (base64 128 bytes), coreAbiVersion, and stackSize fields.
 *
 * Example:
 *   BRUCE_APP_MANIFEST("{\"appName\":\"My app\",\"appIcon\":\"...\","
 *                       "\"coreAbiVersion\":4,\"stackSize\":8192}");
 */
#define BRUCE_APP_MANIFEST(json) \
    __attribute__((section(".bruce.manifest"), used)) \
    static const char bruce_manifest[] = json
