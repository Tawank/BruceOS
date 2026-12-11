/* Flasher: writes a merged firmware image to the board's Wi-Fi/Bluetooth
 * coprocessor (the ESP32-C6 on an ESP32-P4's SDIO bus) through its ROM
 * loader, with esp-serial-flasher. Usage: flasher [image.bin [address]];
 * with no image it asks for one. The address defaults to 0x0, where a
 * merged image (esptool merge-bin) goes. */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core_sdk/coprocessor.h"
#include "core_sdk/dialog.h"
#include "core_sdk/memory.h"
#include "core_sdk/result.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"
#include "core_sdk/storage.h"
#include "esp_loader.h"
#include "port.h"

#define FLASHER_BLOCK_SIZE 1024u
/* Time to press and hold the BOOT button before the reset. */
#define FLASHER_HOLD_COUNTDOWN_S 5
#define FLASHER_PATH_MAX 256

static const char *flasher__error(esp_loader_error_t error) {
    switch (error) {
    case ESP_LOADER_SUCCESS: return "success";
    case ESP_LOADER_ERROR_TIMEOUT: return "timeout";
    case ESP_LOADER_ERROR_IMAGE_SIZE: return "image larger than the flash";
    case ESP_LOADER_ERROR_INVALID_MD5: return "MD5 mismatch";
    case ESP_LOADER_ERROR_INVALID_PARAM: return "invalid parameter";
    case ESP_LOADER_ERROR_INVALID_TARGET: return "unknown chip";
    case ESP_LOADER_ERROR_UNSUPPORTED_CHIP: return "chip not supported over SDIO";
    case ESP_LOADER_ERROR_UNSUPPORTED_FUNC: return "not supported by the chip";
    case ESP_LOADER_ERROR_INVALID_RESPONSE: return "invalid response";
    default: return "failed";
    }
}

static const char *flasher__chip(target_chip_t chip) {
    switch (chip) {
    case ESP32C5_CHIP: return "ESP32-C5";
    case ESP32C6_CHIP: return "ESP32-C6";
    case ESP32C61_CHIP: return "ESP32-C61";
    default: return "an ESP";
    }
}

static void flasher__wait_key(void) {
    char key;
    size_t size = 0;
    stdio__printf("\nPress any key to exit.\n");
    (void)stdio__flush_input();
    (void)stdio__read(&key, 1, UINT32_MAX, &size);
}

/* Writes the file at `address`, padded with 0xFF to a multiple of 4 as
 * the loader wants it; esp_loader_flash_finish() checks its MD5. */
static esp_loader_error_t flasher__write(esp_loader_t *loader, bruce_file_id_t file, uint32_t size,
                                         uint32_t address) {
    uint8_t *block = memory__malloc(FLASHER_BLOCK_SIZE);
    if (block == NULL) {
        stdio__printf("Out of memory.\n");
        return ESP_LOADER_ERROR_FAIL;
    }
    esp_loader_flash_cfg_t cfg = {
        .offset = address,
        .image_size = (size + 3u) & ~3u,
        .block_size = FLASHER_BLOCK_SIZE,
    };
    stdio__printf("Erasing %lu bytes at 0x%lx...\n", (unsigned long)cfg.image_size, (unsigned long)address);
    esp_loader_error_t error = esp_loader_flash_start(loader, &cfg);
    if (error != ESP_LOADER_SUCCESS) {
        stdio__printf("Erasing failed: %s.\n", flasher__error(error));
        memory__free(block);
        return error;
    }

    uint32_t written = 0;
    int shown = -1;
    while (written < cfg.image_size) {
        uint32_t want = cfg.image_size - written;
        if (want > FLASHER_BLOCK_SIZE) want = FLASHER_BLOCK_SIZE;
        uint32_t from_file = written < size ? size - written : 0;
        if (from_file > want) from_file = want;
        size_t got = 0;
        while (got < from_file) {
            size_t part = 0;
            if (storage__read(file, block + got, from_file - got, &part) != BRUCE_OK || part == 0) break;
            got += part;
        }
        if (got != from_file) {
            stdio__printf("\nReading the image failed.\n");
            error = ESP_LOADER_ERROR_FAIL;
            break;
        }
        memset(block + from_file, 0xFF, want - from_file);
        error = esp_loader_flash_write(loader, &cfg, block, want);
        if (error != ESP_LOADER_SUCCESS) {
            stdio__printf("\nWriting at 0x%lx failed: %s.\n", (unsigned long)(address + written),
                          flasher__error(error));
            break;
        }
        written += want;
        int percent = (int)((uint64_t)written * 100u / cfg.image_size);
        if (percent != shown) {
            stdio__printf("\rWriting: %3d%%", percent);
            shown = percent;
        }
    }
    memory__free(block);
    if (error != ESP_LOADER_SUCCESS) return error;

    stdio__printf("\nVerifying...\n");
    error = esp_loader_flash_finish(loader, &cfg);
    if (error != ESP_LOADER_SUCCESS) stdio__printf("Verifying failed: %s.\n", flasher__error(error));
    return error;
}

static int flasher__run(const char *path, uint32_t address) {
    bruce_file_id_t file;
    if (storage__open(path, BRUCE_STORAGE_OPEN_READ, &file) != BRUCE_OK) {
        stdio__printf("Can't open %s.\n", path);
        return 1;
    }
    uint64_t end = 0;
    if (storage__seek(file, 0, SEEK_END, &end) != BRUCE_OK || storage__seek(file, 0, SEEK_SET, NULL) != BRUCE_OK ||
        end == 0 || end > UINT32_MAX - address) {
        stdio__printf("Can't read %s.\n", path);
        (void)storage__close(file);
        return 1;
    }
    uint32_t size = (uint32_t)end;
    stdio__printf("Image: %s\n%lu bytes, written at 0x%lx.\n\n", path, (unsigned long)size,
                  (unsigned long)address);

    bruce_result_t result = coprocessor__claim();
    if (result != BRUCE_OK) {
        if (result == BRUCE_ERR_BUSY) {
            stdio__printf("The coprocessor is in use: turn Wi-Fi and Bluetooth off (or restart) first.\n");
        } else if (result == BRUCE_ERR_NOT_FOUND || result == BRUCE_ERR_UNSUPPORTED) {
            stdio__printf("This board has no coprocessor on SDIO to flash.\n");
        } else {
            stdio__printf("Can't take the coprocessor: %s.\n", result__to_string(result));
        }
        (void)storage__close(file);
        return 1;
    }

    bool hold = !coprocessor__has_boot_pin();
    if (hold) {
        stdio__printf("Press and hold the coprocessor's BOOT button\n"
                      "(SW3 on the T-Display P4) until it says Connected.\n");
        for (int s = FLASHER_HOLD_COUNTDOWN_S; s > 0; --s) {
            stdio__printf("\rResetting in %d s ", s);
            if (runtime__delay(1000) != BRUCE_OK) {
                (void)coprocessor__release();
                (void)storage__close(file);
                return 1;
            }
        }
        stdio__printf("\n");
    }

    flasher_port_t port = {.port.ops = &flasher_port_ops};
    esp_loader_t loader;
    esp_loader_error_t error = esp_loader_init_sdio(&loader, &port.port);
    if (error == ESP_LOADER_SUCCESS) {
        stdio__printf("Connecting...\n");
        esp_loader_connect_args_t connect = ESP_LOADER_CONNECT_DEFAULT();
        error = esp_loader_connect(&loader, &connect);
        if (error != ESP_LOADER_SUCCESS) {
            stdio__printf("Can't connect: %s.\n", flasher__error(error));
            if (hold) stdio__printf("Was BOOT held through the reset?\n");
        } else {
            stdio__printf("Connected to %s%s.\n", flasher__chip(esp_loader_get_target(&loader)),
                          hold ? ": BOOT can go" : "");
            error = flasher__write(&loader, file, size, address);
            if (error == ESP_LOADER_SUCCESS) {
                esp_loader_reset_target(&loader);
                stdio__printf("Done. Wi-Fi and Bluetooth use the new firmware from their next start.\n");
            }
        }
        esp_loader_deinit(&loader);
    } else {
        stdio__printf("Can't set the loader up: %s.\n", flasher__error(error));
    }
    (void)coprocessor__release();
    (void)storage__close(file);
    return error == ESP_LOADER_SUCCESS ? 0 : 1;
}

int app_main(int argc, char **argv) {
    if (argc > 1 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        stdio__printf("Usage: flasher [image.bin [address]]\n"
                      "Writes a merged image to the Wi-Fi/Bluetooth coprocessor (0x0 by default).\n");
        return 0;
    }
    char path[FLASHER_PATH_MAX];
    if (argc > 1) {
        strncpy(path, argv[1], sizeof(path) - 1);
        path[sizeof(path) - 1] = '\0';
    } else if (dialog__pick_file("/", ".bin", path, sizeof(path), "Coprocessor image") != BRUCE_OK) {
        return 0;
    }
    uint32_t address = 0;
    if (argc > 2) {
        char *end = NULL;
        unsigned long value = strtoul(argv[2], &end, 0);
        if (end == argv[2] || *end != '\0' || value % 4u != 0) {
            stdio__printf("Bad address %s: a multiple of 4, e.g. 0x10000.\n", argv[2]);
            return 1;
        }
        address = (uint32_t)value;
    }
    stdio__printf("Coprocessor flasher\n\n");
    int status = flasher__run(path, address);
    flasher__wait_key();
    return status;
}
