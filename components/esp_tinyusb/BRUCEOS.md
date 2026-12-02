# BruceOS esp_tinyusb fork

Vendored from the ESP Component Registry, `espressif/esp_tinyusb` 3.0.1
(esp-usb commit `886f674726249a3a44fbfbdef8657c8385e1dd4e`, TinyUSB 0.21.0~6).

Trimmed: `test_apps/` and every `tinyusb/src/portable/` driver except
`synopsys/dwc2` (the ESP32-S2/S3/P4 USB OTG controller).

Patched (search for "BruceOS patch"):

- MTP: `tinyusb_mtp_set_hooks()` in `include/tinyusb_mtp.h`. Upstream MTP
  storages must be FATFS paths (it sizes them with `esp_vfs_fat_info()`);
  the `space` hook lets BruceOS expose its LittleFS root too, and the
  `hidden` hook keeps other filesystems' mount directories (`/sdcard`, extra
  partitions) out of the LittleFS storage's listing. Touches
  `mtp/tinyusb_mtp.c`, `mtp/tinyusb_mtp_operations.c`,
  `mtp/tinyusb_mtp_object_store.c` and `include_private/mtp/tinyusb_mtp_context.h`.
