# Flasher

Writes a firmware image to the board's Wi-Fi/Bluetooth coprocessor: the
ESP32-C6 on the ESP32-P4's SDIO bus (LilyGO T-Display P4). It goes through
the C6's ROM loader with [esp-serial-flasher](https://github.com/espressif/esp-serial-flasher)'s
SDIO protocol (experimental upstream, C5/C6/C61 only), on BruceOS's
`core_sdk/coprocessor.h`.

The image is a merged one (`esptool.py merge-bin`, or `idf.py merge-bin`),
written at 0x0 unless an address is given; the write is checked by MD5.
For Wi-Fi and Bluetooth that is ESP-Hosted's `network_adapter` slave built
for esp32c6 with the SDIO transport.

```
flasher                      # pick the .bin
flasher /sd/c6.bin           # at 0x0
flasher /sd/app.bin 0x10000  # elsewhere
```

## BOOT button

The T-Display P4 wires the C6's boot strap (IO9) only to the SW3 button, so
BruceOS can reset the C6 but not select download mode: hold SW3 when asked,
through the reset, until it says Connected. A board whose HAL `coprocessor`
device has a `boot` pin needs no button.

Wi-Fi and Bluetooth must be off: they hold the coprocessor while on.
Restart if one of them has run since boot.

## Building

```
python3 native_apps/tools/build_apps.py --target elf --idf-target esp32p4 --app flasher
```

esp-serial-flasher 2.1.0 is fetched into `managed_components/`; only the
sources its SDIO path uses are compiled into `main` (`main/CMakeLists.txt`).
