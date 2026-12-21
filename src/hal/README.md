# src/hal

Bruce's hardware layer: a tree of devices described by the board and bound
to drivers, after Linux's device model (buses, drivers, GPIO descriptors,
regulators, deferred probe) and Zephyr's static device definitions.

All of a board's wiring is here. Kconfig (`src/Kconfig.projbuild`) keeps
only what must be known at build time: code a board has no use for and
sizes, such as the screen's.

## Pieces

- **Device** (`hal_device_t`, `hal.h`): constant data from the board (name,
  driver, parent bus and address, pins by role, power rails, driver
  settings) plus a small state record (`hal_device_state_t`). A device with
  no driver is just a named set of pins and rails for code in `src/core`
  that drives the hardware itself: `buttons`, `gps`, `modem`.
- **Driver** (`hal_driver_t`): a name, a class, `probe`, optional
  `suspend`/`resume`, and the class's operations (`api`). It never knows the
  board: everything it needs comes from its device.
- **Classes**: `HAL_CLASS_I2C` (`hal_i2c.h`), `HAL_CLASS_SPI` (`hal_spi.h`),
  `HAL_CLASS_BATTERY` (`hal_battery.h`), `HAL_CLASS_TOUCH` (`hal_touch.h`),
  `HAL_CLASS_KEYPAD` (`hal_keypad.h`), `HAL_CLASS_ENCODER`
  (`hal_encoder.h`), `HAL_CLASS_IMU` (`hal_imu.h`),
  `HAL_CLASS_HAPTIC` (`hal_haptic.h`), `HAL_CLASS_CHARGER` (`hal_charger.h`),
  `HAL_CLASS_GPIO` (`hal_gpio.h`), `HAL_CLASS_RF` (`hal_rf.h`),
  `HAL_CLASS_DISPLAY` (`hal_display.h`), `HAL_CLASS_RAIL` (`hal_rail.h`),
  `HAL_CLASS_AUDIO` (`hal_audio.h`), `HAL_CLASS_SD` (`hal_sd.h`),
  `HAL_CLASS_IR` (`hal_ir.h`), `HAL_CLASS_NRF24` (`hal_nrf24.h`). More come with the drivers that need them.
- **Pins** (`hal_pin_t`): a controller and a pin number. The controller is
  NULL for the SoC's GPIO, or any GPIO-class device: an I2C expander pin
  works exactly like an ESP pin. Levels are logical; `HAL_PIN_ACTIVE_LOW`
  flips them.
- **Rails**: a supply switched by a pin, counted on while any powered device
  uses it (`hal_device_power()`). Probing turns it off, unless it has
  `.keep` and is on: after an ESP restart (an expander keeps its outputs)
  the chip behind it keeps running, and its driver takes it from there.
- **Hogs** (`hal_hog.h`): pins held active or inactive from boot, for chips
  with no driver yet or that must stay quiet until theirs runs (Linux's
  GPIO hogs), such as chip selects on a shared SPI bus. A board whose
  power circuit or battery sense needs a pin held from boot (the LilyGO
  T-Display and T-Embed boards) names that hog `power_hold`, pin `hold`;
  powering off lets go of it.

## Startup

`hal__init()` (first thing in `app_main()`) probes the
board's devices in passes until nothing changes. A device is probed only
once its bus, the controllers of its pins and its rails are ready; until
then it waits (deferred probe), so the board may list devices in any
order. A probe returning `BRUCE_ERR_NOT_FOUND` on a device marked
`.optional` leaves it `absent` rather than `failed`; `BRUCE_ERR_BUSY` asks
to be tried again on the next pass. `hal__suspend()`/`hal__resume()` walk
the ready devices in reverse and forward probe order.

The `hal` shell command lists every device with its driver, bus and state,
plus a line from the driver's optional `describe` (e.g. what a chip
reported at probe).

## A board

`boards/<id>/board.c` is built into the firmware when it exists, else
`board_none.c` (no devices: lookups find nothing, power calls do nothing).
The id is `CONFIG_BRUCE_BOARD_ID`, which a board with a `board.c` sets in
its `sdkconfig.defaults`, so any build directory gets it (`build/` after
`tools/board.py --set-default`, as well as `build-board/<id>`).

```c
HAL_I2C_MASTER(i2c0, .port = 0, .sda = 13, .scl = 14, .pullup = true, .speed_hz = 400000);
HAL_DEVICE(xl9555, .driver = &xl9555_driver, .bus = &i2c0, .address = 0x20, .config = &xl9555_config);
HAL_RAIL(gps_power, .enable = HAL_PIN(xl9555, 2));
HAL_DEVICE(gps, HAL_RAILS(&gps_power));
HAL_DEVICE(modem, HAL_PINS({"pwrkey", HAL_PIN(xl9555, 8)}), HAL_RAILS(&modem_power));
HAL_BOARD("LilyGO T-Deck MAX", &i2c0, &xl9555, &gps_power, &modem_power, &gps, &modem);
```

Device names are how code finds them, so they name the role (`gps`,
`modem`), not the chip. Moving a pin to another controller, or a supply to
another rail, changes only the board file.

Built-in devices come from the board file. After storage starts, Core can
construct a descriptor for validated external wiring and register it with
`hal__register_external()`. These devices appear in `hal` and use the same
dependency, probe and suspend order as built-in devices. Their descriptors
live until reboot. The external GPS is registered this way as `gps`.

Boards can declare optional wiring presets with `HAL_BOARD_WITH_WIRING()`.
Each preset has a type, a display label, pins by role, and any bus or
device-specific settings it needs. Presets describe wiring and acquire no
pins. ExtMod uses them to show suggestions and list the exposed pins with
their current HAL owners.

What most boards have alike comes from macros: `HAL_I2C_MASTER()`,
`HAL_SPI_MASTER()`, `HAL_RAIL()`, `HAL_HOG()`, `PWM_LED_BACKLIGHT()`, and the
`LCD_GAP_*` tables. Boards that are versions of one another share a header in
a `boards/<name>-common` directory (the Cardputers, the T-Display-P4s). They
can share an `sdkconfig.defaults` there too: a board's `common` file names
the directory, whose defaults are then loaded before its own.

A board's `sdkconfig.defaults` sets the chip (`CONFIG_IDF_TARGET`),
`CONFIG_BRUCE_BOARD_ID`, memory and flash, and the options of
`src/Kconfig.projbuild` that differ from their defaults. Its first line is
the summary `tools/board.py --list` prints.

## Buses

`hal_i2c_master_driver` and `hal_spi_master_driver` set up one of the
ESP32's controllers from the board's pins. A chip's driver gets its handle
with `hal_i2c_open()` or `hal_spi_open()` and never names a port, host or
bus pin. Drivers built on an ESP-IDF one that adds the chip itself (the SD
card, SPI displays) take the host from `hal_spi_bus_config()`, already set up. An
app's I2C or SPI device on a board bus's pins shares that bus as well.

The SD card is board.c's `sd`, and its driver says how it is wired:
`sd_spi_driver` on an SPI bus it may share, with a `cs` pin, or
`sd_mmc_driver` on SDMMC slot 0 with all four data lines (the T-Display-P4s,
whose Wi-Fi coprocessor uses slot 1). Core's storage mounts it and lends the
bare card to USB Drive mode through `hal_sd.h`.

A device on a UART (`gps`, `modem`) has its port and baud rates in a
`hal_uart_config_t` (`hal_uart.h`) and pins `rx` and `tx`, named from the
ESP's side; `hal_uart_open()` opens it. The modem's `ri` and `dtr` pins are
optional.

## Audio

An audio device plays, records or both, by the operations its driver has:
`i2s_audio_driver` (an I2S amplifier) and `pwm_buzzer_driver` play,
`pdm_mic_driver` records, and `es8311_audio_driver` also records when the
board gives it a `data_in` pin. A board lists as many as it has; one output
and one input are used at a time, the first of each unless the user picks
another in **Config → Audio**, which is remembered by device name. Devices
wired to a common pin, such as the Cardputer's microphone clock and speaker
`lrclk`, take turns: `hal_audio.c` sees it from their pins.

```c
HAL_DEVICE(mic, .driver = &pdm_mic_driver, HAL_PINS({"clock", HAL_SOC_PIN(39)}, {"data", HAL_SOC_PIN(42)}));
```

USB headsets (`hal_audio_usb.c`) are not board devices: they come and go
and are listed after the board's.

## Display

A display-class driver (`drivers/display/`) takes RGB565 rectangles from
Core's display (`src/core/display`) and puts them on its panel
(`hal_display.h`): `lcd.c`'s `st7789_driver` and `ili9341_driver` through
ESP-IDF's esp_lcd, on an SPI bus or, with pins `wr` and `d0`..`d7` and no
bus, the 8-bit parallel i80 bus; `uc8253.c` for the T-Deck MAX's e-paper,
which keeps a 1-bit frame and refreshes it from its own task; `mipi_dsi.c`
for an ESP32-P4's MIPI-DSI video-mode panel (the T-Display-P4's HI8561 and
RM69A10), which sends the board's init table over DBI and copies each
rectangle into the DPI framebuffer with the PPA, turned for the rotation in
hardware. The panel
comes up on the first `hal_device_get()`, when Core's display starts, and
its rails (CoreS3's backlight enable) after it. Core gives the driver its
callbacks first (`hal_display_set_callbacks()`): a transfer finished, and
for e-paper, pull what changed before a refresh and the dither and full
refresh settings. Rotation gaps, the bus and the clock are the board's
(`lcd_config_t`); the panel's size and whether it is e-paper stay in Kconfig
(`BRUCE_DISPLAY_WIDTH`/`HEIGHT`/`EPAPER`), since they size Core's
framebuffer at build time.

The backlight is board.c's `backlight`, any LED-class device: Core sets it
with `hal_led_set()` and fades it with `hal_led_fade()`. Most boards use
`pwm_led_driver` with 13 bits, fading and, where the boost converter
flickers at full duty, a `max` below 255. A light that is only switched
(Core2's AXP192 LDO2, a hog; CoreS3's AW9523 pin, a rail on the display)
has no `backlight` and doesn't dim. `drivers/gpio/aw9523.c` and
`drivers/pmic/axp192.c` (its supplies as GPIO-class pins) switch those. An
AMOLED has no backlight either: its `backlight` is
`mipi_dsi_brightness_driver` on the display (`.bus`), which sets the
panel's brightness register.

Supplies the ESP32-P4 makes itself, such as the MIPI D-PHY's 2.5 V, are
`drivers/power/esp_ldo.c` devices, which switch an on-chip LDO on at probe
and hold it.

## Battery

A battery-class driver (`drivers/battery/`) reads charge and whether
external power is in: `bq27220.c` a fuel gauge, `axp_battery.c` the AXP2101
and AXP192 PMICs, `adc_battery.c` a cell behind a 1:2 divider on an ADC pin
(`sense`). The board's level is its first battery device's. The `device_bus`
process polls it with `hal_battery_read()`, except a driver marked
`on_demand` (the ADC), which `device__get_battery()` reads itself. Without a
battery device the level is `BRUCE_ERR_UNSUPPORTED`.

A charger-class driver (`drivers/charger/`, e.g. `sy6970.c`) reports what
is plugged into the USB port, whether the input is usable, the charge state
and, while plugged in, the port voltage and charge current. `device_bus`
reads its status every second (no interrupt: LilyGO wires none on the
T-Deck MAX) and measures with the battery level every 5 s. It then decides
`device__is_charging()` (a usable input, not OTG) instead of the gauge, and
`device__get_power()` returns the whole reading. The SY6970 driver writes only REG02's one-shot
measurement bit, and only while something is plugged in, so the chip
keeps its default charge settings. Its optional `set_otg` powers the USB
port from the battery (`hal_charger_set_otg()`, for USB host); while
on, the driver resets the chip's I2C watchdog on every read. Its optional
`ship_mode` cuts the battery off for power-off (`hal_charger_ship_mode()`:
the SY6970's BATFET_DIS, at once); the chip's /QON button or a USB plug
turns it back on.

## Input

A touch driver (`drivers/touch/`, e.g. `cst3530.c`) reports a point in
screen pixels, turned by its board-given `hal_touch_orientation_t`, and
any touch key held. A keypad driver (`drivers/keypad/`, e.g. `tca8418.c`)
hands out matrix key changes one at a time; what a key means stays with
the keyboard layout in `src/modules/input`, picked in Kconfig
(`BRUCE_KEYBOARD_LAYOUT_*`). `matrix.c` scans the Cardputer's matrix itself
and numbers the keys as the ADV's TCA8418 does, so both share a layout. An
encoder driver (`drivers/encoder/quadrature.c`) counts detents, each a PREV
or NEXT press; with one, the input process polls every 5 ms. The
`device_bus` and input processes use the board's first device of each class.

Buttons are the pins of the driverless `buttons` device, by role: `select`,
`a`, `b`, `c`, `d` and `esc` (Esc/Back). `select` also wakes the device from
sleep.

`cst3530.c` and `tca8418.c` pulse their `reset` pin at probe and set the chip up on the
first read, so boot doesn't wait for the chips to start. `gt9895.c`
finds its report address in the firmware's runtime info then, and reads
reports as events, as Linux's goodix_berlin does: a finger stays down until
a report says it lifted. `hi8561_touch.c`, the touch half of a display
driver, is reset on that first read too, once the display is up. With an
`interrupt` pin on the SoC, they go to the chip only after it was active
(`hal_pin_irq_enable()`, `hal_pin_irq_take()`), while a finger is down or
key events are left, and once a second in case one was missed. The
keypad's interrupt is level-triggered and masked until taken, so the same
pin wakes light sleep; touch, which only pulses its line, uses the edge.
`hal_pin_irq_set_hook()` lets Core wake its waiting pollers. Otherwise every read
goes to the chip.

## LEDs

An LED-class driver sets a brightness from 0 to 255 (`hal_led_set()`).
`pwm_led_driver` (`drivers/led/pwm_led.c`, like Linux's leds-pwm) dims
the SoC pin named `led` with an LEDC timer and channel that board.c gives
it. Core's `device__set_keyboard_light()` drives the device named
`keyboard_light`, at its saved level from boot and off while the device
sleeps.

## Radios

An RF-class driver (`drivers/rf/`: `sx1262.c`, `cc1101.c`) is a sub-GHz
transceiver on an SPI bus. It gives the bands it tunes and measures the
signal on a frequency, once (`hal_rf_rssi()`) or at a fixed interval
(`hal_rf_capture()`, holding the bus meanwhile), between `hal_device_get()` and
`put()`: `start` powers the chip and sets it up, `stop` puts it to sleep and
cuts its rail. Apps reach them through Core's `core_sdk/rf.h`, which lets
one process at a time hold a module, or several listen through Core's task.
`capture` skips re-tuning when the chip already receives on that frequency,
so back-to-back captures follow on without a gap. The T-Deck MAX's SX1262 is board.c's
`lora`, with its TCXO and antenna switch settings in `sx1262_config_t`.

The 2.4 GHz nRF24L01 (`nrf24l01.c`, board.c's `nrf24`) is a class of its own,
`HAL_CLASS_NRF24`: it has channels and an activity detector, not frequencies
and signal strength. Its driver touches the pins only on first use, and tells
a missing chip then.

## Infrared

`rmt_ir_driver` (`drivers/ir/rmt_ir.c`) sends on the `tx` pin of board.c's
`ir` and receives on `rx`, as RMT symbols in us; a board may have only one of
the two. It holds an RMT channel only for the length of a call. The protocols
are Core's (`src/core/ir`).

## Coprocessor

On an ESP without a radio (the ESP32-P4), Wi-Fi and Bluetooth come from a
coprocessor over ESP-Hosted: board.c's `coprocessor` device with
`drivers/coprocessor/hosted.c`. Wi-Fi and Bluetooth hold it with
`hal_device_get()`/`put()`: `start` resets the coprocessor and brings the
link up, `stop` takes the link down and holds the coprocessor in reset
through its `enable` pin, which may be any HAL pin (the T-Display-P4's C6
EN is on the XL9535). Swapping the coprocessor or its wiring is a board.c
change.

## Using a device

```c
const hal_device_t *modem = hal_device_find("modem");   /* NULL: the board has none */
hal_device_power(modem, true);                           /* its rails on */
hal_pin_set(hal_device_pin(modem, "pwrkey"), true);      /* wherever that pin is */
```

Each call accepts NULL and does nothing, so code works on boards without
the device.

A driver with `start`/`stop` is brought up on demand: `hal_device_get()`
takes a user (the first runs `start`), `hal_device_put()` drops one (the
last runs `stop`), after Linux's runtime PM. `hal start|stop <device>` does
the same from the shell. The BHI260AP uses it to upload its firmware from
`/lib/firmware/bhi260ap.fw` (or the SD card's `/lib/firmware`; the file is
in `sd_files/lib/firmware`) only when something needs the sensor.

## A driver

One file under `drivers/<class>/`, with a header giving its settings struct
and `extern const hal_driver_t <chip>_driver;`. `probe` gets everything
from the device: `hal_i2c_open(device, ...)` for its bus handle,
`hal_device_pin(device, "reset")` for pins, `device->config` for settings,
and keeps its own state in `device->state->data`. A board only links the
drivers it names, so an unused driver costs no flash.
