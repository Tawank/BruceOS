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
- `include/tusb_config.h`: on S2/S3 the endpoint buffers go in `.bss`
  instead of `DRAM_DMA_ALIGNED_ATTR` (`.dram1`, initialized data), which
  stored ~4.7 KB of zeros in the app image.

MSC and MTP live in the /lib `usb_storage` library, not the firmware
(`components/usb_storage_lib`, `src/core/usb/usb_storage_lib.h`):

- `include/tusb_config.h`: `CFG_TUD_MSC`/`CFG_TUD_MTP` follow Kconfig only
  when `BRUCE_USB_STORAGE_LIB` is defined (the library's compile); 0 in the
  firmware, whose TinyUSB gets the library's driver through
  `usbd_app_driver_get_cb()`.
- `CMakeLists.txt`: MSC and MTP sources are left out here;
  `components/usb_storage_lib` compiles them.
- `tinyusb.c`: the MSC automount calls in `tud_mount_cb()`/`tud_umount_cb()`
  test `CFG_TUD_MSC` instead of `CONFIG_TINYUSB_MSC_ENABLED`.
- `msc_device.c`, `mtp_device.c` (`BRUCE_USB_STORAGE_LIB`): the endpoint
  buffers come from internal DMA-capable RAM between the driver's init and
  deinit; the library itself sits in PSRAM, which USB DMA can't reach.
- `tinyusb_mtp_transport.c` only overrides TinyUSB's weak `tud_mtp_*`
  callbacks, so nothing pulls it from an archive and the weak stubs would
  answer no MTP command (libmtp: "failed to open session"):
  `tools/build_libs.py` links the library with `-u mtp_dispatch`.
