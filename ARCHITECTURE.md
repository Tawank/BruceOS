# BruceIDF Architecture Contract

## Purpose

BruceIDF is a new ESP-IDF implementation of Bruce OS.  `BrucePIO_legacy/` is a
reference repository to migrate feature-by-feature; it is not code to modify,
delete, or refactor in place.

The Core is deliberately small.  It owns runtime state, policy, hardware, and
safe application interfaces.  Everything a person uses is an application or a
module above that Core.

The design goal is one implementation per capability:

```
ELF application ─┐
JavaScript app ──┤
WebAssembly app ─┼─> public Core API ─> ESP-IDF / hardware
terminal command ┤
launcher module ─┘
```

No JavaScript binding, serial command, launcher menu, or feature module may
implement a second copy of Wi-Fi, storage, configuration, display, or other
hardware behavior.

## Boundaries

### Core owns

- bootstrap and system configuration;
- process, runtime, and app_runner, including its pluggable loader registry;
- permission decisions and resource ownership;
- memory, file, dialog, display, network, SSH, radio, and other HAL APIs;
- the normalized event loop, including foreground-only delivery and injection;
- all ESP-IDF calls and hardware handles.

Core has no launcher menu, application menu, theme policy, or feature-specific
screen.  Renderer-neutral primitives such as `dialog__choice()` are Core APIs;
the active process context selects a GUI or terminal renderer.  Core also does
not own any particular file-format loader: it owns the registry that lets a
module claim an extension, not the ELF loader or JavaScript runner
themselves (see "Loader modules" below).

### Apps and modules own

- menus, launchers, terminal UX, file-manager UX, settings screens, and
  feature workflows;
- translating user intent into public Core API calls;
- application-specific presentation and state;
- loader modules: the code that turns a file of one specific extension
  (`.elf`, `.js`, or any other third-party format such as `.py`) into a
  running process.  A loader module registers itself with app_runner's loader
  registry; being "the ELF loader" or "the JS runner" gives it no Core
  access that a new third-party loader module would not also have;
- physical-input adapters, including board scanning, key normalization, and
  configured hotkey dispatch. Adapters inject events into Core's event loop.

Built-in modules are compiled into firmware.  ELF, JavaScript, and WebAssembly apps are
external applications.  Built-ins use the same public SDK API and lifecycle as
external apps, but their permission checks always pass.  Neither kind of app
uses private Core headers or ESP-IDF directly.

`modules/input` is a narrow hardware-adapter exception: it may use the ESP-IDF
GPIO timing primitives needed to sample the selected board and public Core bus
APIs for peripheral-backed input, but it owns no Core queue or process policy
and receives no private Core access. It emits only normalized events through
`input__inject()` and remains a normal app_runner-managed process.

The one deliberate exception is `modules/selftest`, a built-in diagnostic app
whose entire purpose is validating Core's private implementation (process
registry, memory tracking, resource cleanup, and so on as Core grows).  It is
allowed to include `src/core/` private headers and call FreeRTOS/ESP-IDF
directly, the same way Core source itself does.  It still has no special
launch path: it is registered and run through app_runner like any other
built-in (`app_runner__run("selftest", ...)`, from the launcher, or from the
terminal), and it is never a dependency of another app or module.  No other
built-in gets this exemption.

## Bootstrap and launcher selection

`main.c` initializes storage, configuration, stdio, display, and the Core event
loop, registers the built-ins, then starts each command line in `startupApps` in order. The default
list is `bootanimation`, `input`, `serial_commands`, and `launcher -s`.

`launcher` is a small module under `modules/utils/`.  Its
`launcher_app_main()` entry reads `launcherApp` from `/config/bruce.conf` using the
public Config API and starts that command with app_runner.  The default is
`bruce_launcher`; an empty or unstartable configured value falls back to
`bruce_launcher`.

At boot, `launcher -s` waits for the boot animation or another foreground app
to finish, then starts the configured launcher as a GUI. It remains resident and
restarts that launcher whenever it exits and the foreground stack is empty.
Closing or killing the launcher therefore returns the device to its launcher
instead of leaving an unowned display.

`bruce_launcher` is an application, not Core. It reads `/config/launcher.json` and
builds a nested menu from it.  Top-level keys are menu labels; values are either
 a command string (dispatched as-is to `app_runner__run_command()`), a string path starting with `/` that enumerates a
directory (e.g., `"Apps@apps": "/apps"`), or another object defining a submenu.
Labels may end with `@icon-name`; the suffix is hidden from the displayed label
and resolved directly through `icon__get()`. Labels without a suffix have no
launcher icon.
Every submenu automatically appends a `"Back"` entry.  The command strings are
passed as written, except that the launcher prepends a `GUI=1` environment
assignment unless the command already starts with an explicit `GUI=`
assignment (an opt-out, e.g. `"GUI=0 wifi ap start"`).
The launcher starts commands in the foreground by default. A leading `BG=1`
assignment starts one in the background; `BG=0` explicitly selects foreground.
Applications begin in the final state chosen by AppRunner and do not repair
their own startup state.
If `/config/launcher.json` is missing, the launcher writes a default configuration.

The built-in `apps` module provides the default launcher's application browser.
It enumerates regular `.elf`, `.wasm`, and `.js` files from `/apps` and `/scripts`, sorts
them by display name, and starts the selected path through the loader registry.
Valid manifests provide display names; files without usable metadata remain
visible under their filename. The browser passes a `GUI=1` environment
assignment to selected apps when it was itself launched with `GUI=1` and
resumes when the child yields or exits.

## Applications and app_runner

### Entry points

- Every ELF exports `int app_main(int argc, char **argv)`.
- Every built-in registers a uniquely named C function with that same
  signature.  It cannot use the literal global `app_main`, because firmware
  contains multiple modules.
- The built-in ELF loader is additionally exposed as a command named `elf`:
  `elf ./app.elf <args>...` loads the named ELF file and passes the
  remaining arguments to it.  Relative paths starting with `./` are normalized
  to the root directory.  A loaded ELF app with the `execute` permission can
  itself call `app_runner__run_path()` to load another ELF, enabling chains
  such as `elf ./elf_loader.elf ./game.elf` followed by `elf_loader` loading
  `game.elf`.
- A JavaScript file is evaluated first.  If it defines `app_main(argv)`, the
   JavaScript event loop invokes it; it is optional.
- A WebAssembly module exports `main` and imports supported SDK functions from
  the `bruce_sdk` module. WASM pointers are offsets in validated linear memory,
  never native ESP pointers. The WASM host adapter is the sole translation
  boundary and validates complete guest ranges before calling Core.

### Named execution

The public named-run API is:

```c
int app_runner__run(const char *app_name, const char *arg, bruce_launch_mode_t mode);
```

It returns a positive Core process ID on success and a negative `BRUCE_ERR_*`
error code on failure.  `arg` is a shell-style argument string (quotes and
backslash escaping). Registered built-ins receive conventional C arguments:
`argv[0]` is the registered command name, `argv[argc]` is `NULL`, and empty or
`NULL` creates `argc == 1`. Loader-resolved ELF and JavaScript applications
retain their loader-defined argument conventions.

Registered built-in command names can be enumerated in registration order with
`app_runner__command_count()`, `app_runner__command_name()`, and
`app_runner__command_description()`. Built-ins register a non-empty,
static-lifetime description alongside their name, entry point, and stack size.
The returned names and descriptions remain owned by AppRunner. The registered
`man` utility uses this registry: bare `man` lists every command with its
description, while `man <command>` starts the named
command with `--help`. On an interactive terminal both forms feed that output
through `less`; as a pipe producer, `man` emits the same content directly.

AppRunner owns only the shell-style conversion from command text to `argc` and
`argv`. Built-in modules and ELF apps use the public `core_sdk/args.h` parser
when they need commands, options, or named positional arguments. The parser uses
process-owned Core memory, routes help and diagnostics through Bruce stdio, and
reports help, version, invalid input, and allocation failure as statuses instead
of exiting the application process. Named positional getters return borrowed `argv` strings
and return `NULL` when an optional value is absent. Wi-Fi, Bluetooth, clock,
configuration, IR, NRF24, TCP, WebUI, BNU, notification, image, ELF/JavaScript
loader, and terminal commands all use this parser. Commands that forward an
argument remainder explicitly allow trailing positionals; option parsing can
stop at the first positional so forwarded `--` tokens remain data.

Resolution is deterministic and never scans directories:

1. registered built-in module;
2. every registered loader, tried in registration order, matching
   `/bin/<app_name><extension>`, then `/apps/`; in each folder a build for the
   running chip, `<app_name>_<chip><extension>` (e.g. `phone_esp32s3.elf`),
   matches after the plain name;
3. `BRUCE_ERR_NOT_FOUND`.

Core ships built-in ELF and JavaScript loader mappings, so ELF still wins if
both `/bin/<app_name>.elf` and `/bin/<app_name>.js` exist. A third-party loader
can register an extension and the name of the program that handles it, with no
Core change required. Duplicate built-in command names and duplicate loader
extensions are both startup registration errors.

`/config/extensions.conf` (owned by the `filetype` Core module,
`core_sdk/filetype.h`) is consulted next and, when it has a matching entry,
overrides the built-in loader — so users can replace defaults or add
extensions without a restart. Its schema is a `"types"` array of file-kind
descriptors:

```json
{
  "types": [
    {
      "description": "POSIX shell script",
      "program": "shell",
      "extensions": [".sh"],
      "mimetypes": ["text/x-shellscript"],
      "interpreters": ["sh", "bash", "ash", "dash"],
      "icon": "file-code"
    }
  ]
}
```

`program`/`icon` are what AppRunner and the file manager use to open and
label a matching file; `description`/`mimetypes` back the `file` command and
filetype's own description output. If neither a built-in loader nor an
extensions.conf entry matches - typically a path with no extension - AppRunner
falls back to `filetype__identify()`, which samples the file's magic bytes
and, for a `#!` shebang line, matches the interpreter name against entries'
`interpreters` lists (so an extensionless script with `#!/usr/bin/env bash`
resolves the same way a `.sh` file does). See `core_sdk/filetype.h` for the
full detection order, used the same way by the file manager and the `file`
command.

The default extensions table opens `.gpx` tracks in Maps using
`application/gpx+xml`. Filetype recognizes the `WigleWifi-` header in files
without a configured extension and uses the local type `text/x-wigle-csv`
to look up the Maps handler. Ordinary CSV files follow the text fallback.

The file manager offers **Add to startup** for files with a registered
handler. **Open on screen** saves a foreground path command and **Run in
background** uses the default startup launch mode. Both appear in
**Config → System Config → Startup Apps** and take effect on the next boot.

Any caller — including `app_runner__run()` itself — that needs to start an
arbitrary path rather than a `/bin/<name>` command uses the loader-agnostic:

```c
int app_runner__run_path(const char *path, const char *arg, bruce_launch_mode_t mode);
```

which accepts normalized absolute paths and `./` relative paths (which are
mapped to the root directory), but never `.` or `..` components.  It looks up
the loader registered for the path's extension and dispatches to it.  An app with
`execute` may start an ELF, JS, or any other
loader-registered file type from any mounted path this way.  Core does not
discover `/apps/`, `/sdcard/`, or any other folder; launcher and
file-manager apps decide what to enumerate.

Launching another app does not inherit or intersect permissions.  Each target
is its own user-controlled process.

### Loader modules

A loader module owns everything specific to one file format:
decoding/relocating/interpreting its content and running it.  It registers
itself with:

```c
bruce_result_t app_runner__register_loader(const char *extension,
                                            const char *program);
```

`extension` includes the leading dot (for example `.elf`). `program` names the
AppRunner command that receives the matched path as its first argument, along
with any forwarded argument text and environment overlay.
Registration happens once at boot, alongside built-in command registration, in main.c, 
before the first named-run or path-run call. A duplicate extension registration is a startup
error, the same as a duplicate built-in command name.

Turning a decoded image into a live process needs more than an ordinary built-in
gets from `app_runner__register()`, so loaders get two extra public
primitives:

```c
int app_runner__spawn_loader_process(/* permission, GUI, launch mode,
                                      environment overlay, entry, context */);

int app_runner__spawn_loader_process_owned(/* same, plus cleanup callback */);

int app_runner__spawn_loader_process_owned_with_stop(/* same, plus cleanup and
                                                       cooperative stop callbacks */);
```

```c
char *manifest__inspect_path(const char *path);
```

```c
bruce_app_inspection_t *manifest__inspect_elf(const char *path);
```

```c
bruce_app_inspection_t *manifest__inspect_javascript(const char *path);

bruce_app_inspection_t *manifest__inspect_wasm(const char *path);
```

```c
bruce_manifest_t *manifest__parse(const char *json, size_t len);
```

`app_runner__spawn_loader_process()` creates a real Core process that calls
`entry(ctx)` on its own stack, wired into the same foreground stack, resource
registry, and permission checks (`permission_key`, e.g. `"game.elf"`) as any
other process.  Its `entry` is the loader's own `elf_loader__app_main`,
`js__app_main`, or equivalent for future formats, so every loader process entry
follows the same naming convention as a regular `app_main`. The entry returns
an exit code available through `process__wait_status()`.
The owned variant additionally runs `cleanup(ctx)` exactly once after normal
return, force-kill, or cancellation before entry, and is used for loader state
that must survive until process teardown.

These spawn primitives and all format inspectors are part of the ELF SDK export
surface so third-party ELF applications can implement loaders. If a child entry,
stop, or cleanup callback is code inside the parent ELF, that parent must remain
alive until the child exits; returning unloads the ELF image and invalidates its
callbacks.

`manifest__inspect_path()` is the universal manifest JSON extractor provided
by `core/manifest`.  It auto-detects file format (ELF magic, JS comment
block, or whatever a future format uses) and returns the raw manifest bytes as
a process-owned string. The caller must call `memory__free()`. The
launcher, file-manager apps, and terminal tools call this one function to
extract manifest JSON from any file uniformly.

`manifest__inspect_elf()` is the ELF-specific full inspection: it validates
the ELF32 header (magic, `e_machine` vs. this build's target), extracts and
parses the `.bruce.manifest` section, and returns a complete
`bruce_app_inspection_t` with kind, parsed manifest, and ABI-warning flag.
The returned structure is process-owned; the caller must free it with
`memory__free()`.  The ELF loader module calls this directly at launch time.

`manifest__inspect_javascript()` parses the optional leading manifest comment
from a JS file and returns complete inspection metadata; the caller must call
`memory__free()`. `manifest__parse()` parses a JSON string into a `bruce_manifest_t`
that the caller must free with `memory__free()`.

`manifest__inspect_wasm()` validates bounded WebAssembly section envelopes and
returns parsed or filename-fallback metadata. It remains in Core so launchers,
file managers, and external loaders can inspect WASM apps even when the built-in
WASM runtime is omitted.

Loader modules do not provide their own inspection — `core/manifest` owns
that capability, so format-aware manifest extraction is not duplicated across
loaders.

A loader module still includes only `core_sdk/...` headers and the public API of
the third-party runtime it adapts. It gets no Core-private-header exemption,
unlike `modules/selftest`.

Built-in ELF, JavaScript, and WebAssembly loader modules live under `src/modules/loaders/`,
the same as any other module; they have no special standing over a
third-party loader someone else registers the same way.

External ELF module manifests may declare local ESP-IDF component directories,
component archives, linker options, and component `sdkconfig` defaults. Those
dependencies are compiled and linked into the ELF rather than exported from
Core. The external WebAssembly loader uses this mechanism to carry WAMR in its
own image.

### Process lifecycle

Every run creates a Core-managed process. The caller supplies a foreground or
background default. The Core keeps a foreground
stack: foregrounding a new process pushes the prior process; exit or
`process__to_background()` restores the most recent foreground process, falling
back to `bruce_launcher`.

Complete command lines use `app_runner__run_command()`. Leading `NAME=value`
assignments form a temporary child environment overlay. Exact `BG=0` and `BG=1`
override the caller's default launch mode; other values are rejected. Launcher
commands default to foreground, autostart and WebUI commands default to
background, and a `GUI=1` assignment selects a GUI frontend without
determining ownership.
The initial state is established before application entry. Later cooperative
foreground/background transitions remain available through the Process API.

Each managed process has a runtime-only exported environment. At boot, Core
loads global defaults from `/config/.env`; the file accepts `NAME=value`, blank
lines, and `#` comments without command execution or substitution. Core applies
global defaults, deep-copies the parent's environment over them, and finally
applies temporary launch assignments before task creation, so parent, child,
and sibling mutations are isolated. Runtime `environment__global_set()` and
`environment__global_unset()` changes affect only subsequently created processes
and do not rewrite `/config/.env`. A single
FreeRTOS task-local-storage pointer identifies the Core process record; the
record owns environment entries and releases them on normal exit or force-kill.
Process-local environment mutations are not persisted. Persistent global
defaults live only in `/config/.env`; device settings remain Config state in
`/config/bruce.conf`.

Backgrounding changes state and physical-input ownership. A background GUI process
is hidden unless the launcher assigns it a compositor tile; hidden drawing is a
successful no-op. Serial access remains independent of foreground state.

Processes are identified by opaque positive IDs in the range `1..INT_MAX`, never
FreeRTOS handles. IDs do not collide with either live processes or retained
completion records, including when ID allocation wraps.
`process__list()` returns read-only snapshots of live processes including state,
stack high-water mark, sampled CPU percentage, and memory/resource statistics.
After resource and display cleanup, Core retains structured completion status in
a fixed 16-entry table. Natural built-in completion is `EXITED` with the integer
entry-point return value. Loader process entries currently return `void`, so a
successful loader return is reported as `EXITED` with code 0. Cooperative `INT`
and `TERM` completion is `TERMINATED` with the delivered signal and exit code 0;
forced `KILL` completion is `KILLED` with signal `KILL` and exit code 0. Shells
translate either signal completion to `$? = 128 + signal`; this translation is a
shell policy and is not stored in `bruce_process_status_t`.

`process__wait()` is non-consuming and succeeds for retained status as well as a
live process that completes before its timeout. `process__wait_status()` atomically
consumes retained status, so exactly one caller succeeds; any caller with the
`process` permission may consume it, without a parent relationship. When the
table is full, the oldest unconsumed, unpinned completion is evicted. Live slots
remain pinned while waiters are attached, preventing slot reuse and lost-event
races.

`INT`, `TERM`, pause, and resume are cooperative. `process__terminate()` sends
`TERM`; `process__kill()` is an explicit forced `KILL` escape hatch. Cross-process
foreground, signal, pause, resume, and kill operations require the `process`
permission; a process may control itself without it. Status consumption always
requires the `process` permission. Cooperative signals wake Core waits and stdio.
The built-in `process signal <int|term|kill> <id|name>` command exposes delivery
to shell users; `process kill <id|name>` remains the direct forced-kill shortcut.
A cancelled shell wait forwards its pending INT or TERM to the child, waits for a
bounded grace period, and force-kills a child that does not stop.

`runtime__sleep(ms)` interrupts a background process when it is foregrounded;
foreground processes sleep for the full duration.  `runtime__delay(ms)` waits the
requested duration regardless of state.  Both are Core APIs; they hide FreeRTOS
from apps. `runtime__now()` returns monotonic milliseconds since boot for
elapsed-time measurement and must not be interpreted as wall-clock time.
`runtime__timer_start()` creates a process-owned periodic counter: Core
increments the supplied counter at the requested microsecond interval without
calling application code. Timers are independent across processes and are
automatically stopped on normal exit or forced teardown; owners may stop them
early with `runtime__timer_stop()` or block until the next tick with
`runtime__timer_wait()`.
`runtime__to_foreground()` and `runtime__to_background()` let an app promote or
demote only itself without requiring the `process` permission; foregrounding
also marks that app GUI-capable.

### Hardware layer (src/hal)

Boards describe their hardware as a tree of HAL devices in
`boards/<id>/board.c` (buses, GPIO controllers such as IO expanders, power
rails, chips), each bound to a driver, after Linux's device model and
Zephyr's static devices. `hal__init()` probes them early in boot, parents
first, deferring any whose bus, pin controller or rail isn't ready. Core
code finds a device by role name (`hal_device_find("modem")`), asks for its
pins by role and switches its power, without knowing whether a pin is an
ESP GPIO or an expander pin; all of that is in the board file. Kconfig
keeps only what must be known at build time, such as the screen's size. A
build without a board (QEMU) has no HAL devices and those calls do nothing.

On the T-Deck MAX, a hog (`spi2_quiet`) keeps the chip selects of the bus
the SD card, e-paper and LoRa share off from boot; the BHI260AP
(`imu`) loads Bosch's firmware from `/lib/firmware` on its first
`hal_device_get()`. The XL9555 keeps its outputs through an ESP restart
(it is still set up), and the modem and IMU rails (`.keep`) stay on with it,
so the modem stays registered and the IMU keeps its firmware.
`src/hal/README.md` has the details; the `hal` command lists the devices and
their state.

### Device state

`device__get_battery()` returns a battery percentage from 0 through 100. The
level comes from board.c's battery device: a fuel gauge, or an estimate from the
cell's voltage (a PMIC's or a calibrated ADC's). Hardware without one returns `BRUCE_ERR_UNSUPPORTED` rather than a fake
percentage. Configured local wall time comes from `clock__get_local()`, which
fails with `BRUCE_ERR_INVALID_STATE` until the system clock contains a valid
date. These APIs expose state only; launcher status-bar rendering remains
module-owned.

### GPS

`gps__read()` (permission `gps`) returns the latest state of the configured
NMEA receiver. Boards with a built-in receiver declare a `gps` HAL device
in their board definition. The first call powers the receiver on (the board's HAL `gps` device, an XL9555 power
rail on the T-Deck MAX) and
starts a Core task that reads its UART; the task powers it off again after
30 seconds without a call, and power-off cuts it before deep sleep. With no
data Core alternates between the configured baud rate and 9600/38400. On
boards without a configured receiver `gps__is_available()` is false and `gps__read()` returns
`BRUCE_ERR_UNSUPPORTED`. The terminal commands `gps` and `gps status`
print the position every second. **Others → GPS → Status** (`gps status`)
shows live receiver and fix status, coordinates, speed, altitude, course,
satellites used and in view, HDOP, and UTC time. **Others → GPS → GPS
Tracker** (`gps tracker`) samples fresh fixes about once a second and saves
a GPX track on exit. Tracks go in
`/sdcard/BruceGPS`, with `/BruceGPS` as the internal-storage fallback.

**Config → External Modules** (`extmod`) opens a full-screen module list.
**GPS (UART)** offers Cardputer and Cardputer ADV Grove, CoreS3 Port C, and
plain T-Embed header presets. Wiring directions use the host's perspective.
Custom wiring lets the user enter RX and TX GPIOs and a baud rate, with
TX set to -1 for receive-only operation. **Test wiring** checks for valid NMEA at that baud
using a temporary UART session. A fix is optional. Saving writes a
board-specific profile to internal storage. After restart, Core registers
it as the `gps` HAL device, visible in the `hal` shell command. GPS
Status and Tracker read it through the same UART path as built-in GPS.
The external receiver uses its configured baud and receives power from its
own wiring.

**External Modules** also registers a saved CC1101 or NRF24 profile on the
existing SD SPI bus. The original Cardputer, Cardputer Adv and plain T-Embed
offer SD sniffer wiring with a dedicated chip select and GDO0 or CE. Custom wiring lets the user assign CS and GDO0 or CE while using the board’s SPI bus.
The T-Embed CC1101 uses its board-defined radio routing. Radio detection
checks the configured hardware after restart. A detected CC1101 appears in
RF, and the NRF24 app uses the HAL device named `nrf24`.

**UART** and **CH9329** reuse the board's exposed UART connector. The
preset supplies the GPIO pair and UART controller. Custom settings let the
user enter RX and TX GPIOs and set the baud rate. CH9329 defaults to 9600 baud
and its test queries chip information at address 0. The UART test checks
that the configured controller can open.

**SPI** uses the board's exposed SD SPI bus. The user enters a chip-select GPIO
and sets clock and mode. Its test opens and closes
the configured endpoint on the shared bus. After reboot, HAL consumers find
these profiles as `uart`, `spi`, and `ch9329`. UART consumers use
`hal_uart_open()`. The `spi` endpoint supplies a
`spi_device_interface_config_t` in its HAL config for `hal_spi_open()`.
Profiles that claim the same exclusive GPIO or UART controller cannot be saved together.

The `lilygo-t-embed-cc1101` target exposes Grove I2C on GPIO 8 (SDA)
and GPIO 18 (SCL). The NRF24 shield reserves GPIO 43 (CE) and GPIO 44
(CS) on P1.

**I2C device**, **XL9555 / PCA9555**, and **AW9523B** use a
board-declared connector and a configurable 7-bit address. The plain
T-Embed, original Cardputer, Core2 and CoreS3 start an I2C controller when
an I2C profile is enabled. The T-Embed CC1101 shares its existing Grove bus,
and the Cardputer ADV shares its internal I2C bus on Cap-Bus pins 8 (SDA)
and 10 (SCL). The ADV's Grove UART can operate alongside Cap-Bus I2C.
Core2 and CoreS3 expose external I2C on Port A. Addresses must be unique
on each bus. On a connector shared with UART, users can select I2C or UART
wiring by disabling the overlapping profiles.
The generic I2C test checks for an address acknowledgment. Expander tests
show all 16 pin levels. HAL clients can use the registered `xl9555` and
`aw9523` devices as GPIO controllers. UART remains on native pins.

External device profiles share `/config/external-modules.conf`, a versioned
JSON object with the board ID and a `devices` map keyed by profile ID. Each
entry has a `type` and its own settings. Profile edits preserve other entries.

### Motion

`motion__read()` (permission `gps`) returns which way the device has
turned: yaw about the vertical, counterclockwise, from the board's HAL IMU
(`HAL_CLASS_IMU`; the T-Deck MAX's BHI260AP running Bosch's game rotation
vector, accel and gyro without a magnetometer). Yaw is relative and drifts
slowly, so apps use its changes. The first call starts a Core task that
takes the IMU with `hal_device_get()` (on the BHI260AP the first time after
boot uploads its firmware, a few seconds, during which `ready` is false)
and polls the driver at 25 Hz. After five seconds without a call it puts the
device back, which turns the sensor off and keeps any uploaded firmware loaded.
The T-Display P4 V1.0 TFT and AMOLED boards use the ICM-20948 on their second
I²C bus. Its gyro supplies relative yaw, and the accelerometer and AK09916
magnetometer supply a tilt-compensated magnetic heading. Apps can read both
through `motion__read_orientation()` with the same `gps` permission. Maps
uses magnetic heading when available and gives GPS course priority while
moving on compass-equipped devices. On IMUs without a compass it uses
relative yaw, with GPS course still updating the direction of travel.

### Vibration

`haptic__play()` (no permission) starts a click, double click, buzz or
3/4-second alert on the board's HAL haptic device (the T-Deck MAX's DRV2605
with an ERM motor, powered through XL9555 pin 5) and returns at once. The
first effect takes the device with `hal_device_get()`, which powers and sets
up the chip; it is let go two seconds after the last effect (an
`esp_timer`), which powers it off. A ringing call vibrates with an alert
every 1.5 seconds until it is answered or ends.

### Keyboard light

`device__set_keyboard_light()` (config permission) sets the board's HAL
`keyboard_light` LED (the T-Deck MAX's PWM on GPIO 42) from 0 to 100% and
saves it as `keyboardLight` in the config. Core lights it at that level
after the display comes up, and turns it off while `device__sleep()`
sleeps. Settings has it under Display & UI, and the shell as
`config display keyboard-light [percent]`. It is off by default, as in
LilyGO's firmware.

### Dimming and sleep

The input process calls `device__idle_poll()` (`core/device/device_idle.c`)
every poll. Idle time counts from the last input `input__inject()` took
(any source, Bluetooth HID included), a wake from sleep, or a call in
progress, which keeps the screen up while it rings or talks.
- **Dim** (`display.dimTimeout`, Display & UI > Dim time): the backlight
  fades to a quarter of its setting (`display__dim()`, not saved) and the
  keyboard light goes off; any input restores both.
- **Sleep** (`display.sleepTimeout`, Display & UI > Sleep time,
  `config display sleep N`; 0, the default, is never): Core starts
  `suspend` in the background, unless a process called
  `device__prevent_sleep(true)` (cleared when it ends) or `device__awake_reason()` names a call, a file playing, or a
  USB host on the serial console
  (a charger sends no frames, so it doesn't count). A held device tries again a
  sleep time after it was last held.

**Automatic light sleep** (`core/device/device_pm.c`, boards with
`CONFIG_FREERTOS_USE_TICKLESS_IDLE`, the T-Deck MAX so far): ESP-IDF
light-sleeps the chip whenever every task is waiting, and wakes it for the
next due delay, wait timeout or `esp_timer`, so any app's `runtime__delay()`
or `runtime__sleep()` simply ends on time. Core holds an
`ESP_PM_NO_LIGHT_SLEEP` lock while the screen is lit (not dimmed: the touch
controller's interrupt only pulses, too briefly to wake light sleep, so a
dimmed screen notices a touch within a second) and while
`device__awake_reason()` or `device__chip_reason()` names something (GPS on,
the CMUX link for mobile data, a Wi-Fi access point). ESP-IDF holds its own
while a USB host is connected (`USJ_NO_AUTO_LS_ON_CONNECTION`). There's no
frequency scaling, so APB-clocked peripherals keep their timing.
- **Waking:** HAL interrupt pins with `hal_pin_irq_enable(pin, true)`:
  level-triggered and masked until `hal_pin_irq_take()`, so the same level
  wakes light sleep; the keypad, Select and the modem's RI. Touch uses its
  edge (`false`), as LilyGO's driver does, and doesn't wake it.
- **Pollers:** the input and `device_bus` processes wait in
  `device__wait()` for one of those interrupts (up to a second), and poll
  every 20 ms only while a key, button or finger is down.
- **Modem:** an RI pulse while the chip may have slept starts the same
  `AT+CLCC`/`AT+CPMS?` catch-up as after a suspend, since the UART missed
  what came meanwhile. While suspended (and without a call, a data link
  being dialled or a queued request) the modem sleeps too, an idle data
  link included (lwIP sends no LCP echo): DTR high after `AT+CSCLK=1`, which
  puts its network light out (SIMCom's A76XX Sleep Mode note). RI, a request
  or waking drops DTR, waits for `AT`, and catches up the same way.
- **Suspended:** the backlight and keyboard light are off and input is
  dropped, but apps keep running and drawing; an e-paper panel keeps
  updating (a clock keeps ticking). The chip sleeps whenever every task
  waits. `device__prevent_sleep(true)` only stops the suspend; it doesn't
  keep the chip awake.
- **Backlights:** the display and keyboard backlights run LEDC from RC_FAST
  with `LEDC_SLEEP_MODE_KEEP_ALIVE`, so they stay lit.
- **Audio:** stops the I2S clocks (`i2s_channel_disable()`, pins still
  driven) after 3 s of silence, since a running channel holds the chip awake.
- **Bluetooth:** uses controller modem sleep on the main crystal.
- **GPIO isolation:** `ESP_SLEEP_GPIO_RESET_WORKAROUND` is off, so pins keep
  their levels.

`device__sleep()` (`suspend`, the system menu's Sleep, the sleep time) waits
for Select to be released, then turns the screen off and drops input until
Select is pressed or a call comes in. With automatic light sleep the chip
keeps running other processes meanwhile, and `device__wake()` (Clock's
alarms and timers) turns the screen back on. Without it, it is a manual
light sleep that stops everything until Select or the modem's RI. Keys and
touch never end it, so it isn't woken by accident. When the sleep time
started it, with automatic light sleep, input isn't dropped and any key,
button or touch ends it too (`device__pm_next_any_input()`), reaching the
app as usual.
The backlight goes off and back without being saved.

### Cellular

`core/cellular` drives a SIMCom A76xx modem (`BRUCE_CELLULAR_ENABLED`, board.c's `modem`;
the T-Deck MAX's A7682E on UART2). One Core task owns the UART: it powers the
modem with LilyGO's sequence (supply on, PWRKEY pulsed only when `AT` gets no
answer), configures it (`ATE0`, `+CLIP`, `+CREG`/`+CEREG` reports, `IRA`
charset), polls SIM, registration, operator and signal every 20 seconds and
the call list (`AT+CLCC`) every second during a call. API calls (permission
`phone`) are queued to that task and wait for the command's final result.
`cellular__set_enabled()` is saved as `cellular.enabled` in `bruce.conf`, and
an enabled modem is powered on at boot so calls can come in. While it is on,
the signal bars are the `core.cellular` status icon, labelled 2G, 3G or 4G
from the access technology in `+COPS` (`signal-<n>g-<bars>` icons, drawn
on a 16x16 grid at 1.5 SVG units per pixel so they survive the status bar's
scaling). A ringing call
routes the speaker and mic to the modem (the HAL `modem` device's
`audio-select` pin), shows a notification
and runs `GUI=1 phone incoming` (the phone app is single-instance, so a
running one comes to the front); a call that
ends unanswered shows a missed-call notification. The last 16 ended calls
since boot are kept with increasing sequence numbers for
`cellular__get_call_log()`. USSD replies in UCS2 are decoded to UTF-8.

Network → Cellular → Signal Monitor opens the standalone `signalmon` app,
which shows registration, carrier and signal bars.
The screen updates from the modem task’s periodic status readings. The terminal
command `signalmon` prints the current reading.

Text messages use the modem's text mode with `AT+CSDH=1`, so `AT+CMGR`
reports each message's coding. A new message stays on the SIM
(`AT+CNMI=2,1` announces it with `+CMTI`); Core reads it for a notification
and bumps `message_sequence` in the status. `cellular__get_messages()` reads
the stored messages and `cellular__delete_message()` removes one, so an app
saves a message before it is gone and nothing is lost while no app runs.
Bodies in UCS2, 8-bit or with a user data header (a part of a long message,
shown as its own message) come as hex and are decoded to UTF-8, GSM 7-bit
parts unpacked by hand. `cellular__send_message()` sends ASCII as GSM 7-bit
(160 characters) and anything else, or a line break, as UCS2 hex (70). The
line and SMS parsers are pure and covered by the `cellular/parse` and
`cellular/sms` selftests.

`device__sleep()` also wakes on the modem's RI pin (`BRUCE_CELLULAR_RI_GPIO`,
GPIO 7 on the T-Deck MAX; `AT+CFGRI=1` makes RI pulse on calls and texts).
The modem sleeps meanwhile too: with `AT+CSCLK=1` (sent at every modem start,
since the modem doesn't keep it) it sleeps once idle while DTR is high
(`BRUCE_CELLULAR_DTR_GPIO`, GPIO 8 on the T-Deck MAX), still receiving calls
and texts and reporting them on RI. DTR is raised, and held through the
device's light sleep, only while suspended; after waking it is low again and
Core retries `AT` until the modem answers. Its network LED is off while it
sleeps. Lines sent while the UART was stopped are lost, so after every wake Core asks
the modem: `AT+CLCC`, where an incoming call first seen there rings like one
announced by `RING`, and `AT+CPMS?`, where a message count above the one
before sleep announces a missed text.

Mobile data (`cellular__set_data()`, `cellular__set_apn()`, saved as
`cellular.data` and `cellular.apn`; Network > Cellular > Mobile data, `network mobile`) is lwIP PPP over the modem's CMUX
multiplexer, so calls and texts keep working during a data link. The modem
starts at `BRUCE_CELLULAR_BAUD` (115200, about 11 KB/s, too slow for a
128 kbps audio stream); once it answers, `AT+IPR` moves the link to
the fastest of 921600, 460800 and 230400 that works, up to
`BRUCE_CELLULAR_FAST_BAUD`, before CMUX, which keeps the rate it is given. A
rate that fails is undone by sending `AT+IPR` back at that rate. The modem
keeps its rate until it restarts, so after an ESP restart Core looks for it
at every rate and moves it back to the start rate first. Once the
modem is registered, Core sends `AT+CMUX=0` (basic mode, the modem's default
frame size of 1500) and opens DLC 0 to 2. From then on the UART carries
27.010 frames: a `cellular_mux` task splits them, AT traffic goes to DLC 1
(set up again with the same commands, plus `AT+CATR=4` so URCs come there),
and DLC 2 dials `ATD*99#` (after `AT+CGDCONT=1` when an APN is set) and then
carries PPP for an esp-netif PPP interface, registered with Core's network
interfaces (see Network interfaces below), which pick the default route.
Core watches the PPP phase and dials again 10 seconds after the link drops
(LCP echo notices a dead one); a registration report in between does not
end a running link. A DLC 2 that still sits in data mode from the last link
gets `+++` (a second of silence on each side, per the manual) and `ATH`.

### Network interfaces

Every link registers its esp-netif with `core/network/network.c`
(`network__register()`, `network__unregister()` before destroying it): the
Wi-Fi station `wlan0` and access point `ap0`, USB Ethernet `usb0`, mobile
data `ppp0`, and the LilyGO T-Display-P4's onboard IP101 Ethernet `eth0`.
The registry picks the
default route on every IP event: a pinned uplink while it is up, else wired,
then Wi-Fi (connected, not just holding its address), then mobile data. An
access point, an interface with a DHCP server, or an interface without an
upstream gateway is never the route. ESP-IDF tracks DNS servers per interface.
Bruce's DHCP servers advertise the selected uplink's primary IPv4 DNS server
when available and its backup IPv4 DNS server otherwise.

`core_sdk/netif.h` exposes this to apps, behind the `network` permission for
changes: list interfaces and leases, pin the uplink, give an interface a
fixed address, run a DHCP server on it, share the uplink through it with NAT,
or route without NAT. The built-in `network` app (Network > Connections, and
the Connection entries under Network > WiFi, Ethernet and Cellular) shows
them and does the common cases: prefer one for the internet, fixed address or
DHCP, and "Share internet", which gives an interface a fixed address
(192.168.<50 + id>.1/24 unless it has one), a DHCP server and NAT. An automatically
assigned address also serves as the DHCP clients' default gateway. That and
the SDK support Wi-Fi to Ethernet, Ethernet or mobile data to the Wi-Fi access
point, and Ethernet to Ethernet on a T-Display-P4 using its onboard port and
a USB Ethernet adapter. For a directly connected LAN client, set the LAN
interface's static IPv4 address and use that same address as its gateway
before enabling sharing if the interface has yet to obtain an address. An
esp-netif DHCP server exists only on interfaces created for it (the access
point); elsewhere Core runs lwIP's `dhcpserver` on the interface itself, on
lwIP's thread. NAT (`CONFIG_LWIP_IPV4_NAPT`) works on one inside interface at
a time. `CONFIG_LWIP_IP_FORWARD` is on in the build, but
`LWIP_HOOK_IP4_CANFORWARD` (`core/network/bruce_lwip_hooks.h`, added through
`ESP_IDF_LWIP_HOOK_FILENAME` in `src/CMakeLists.txt`) refuses forwarding until
NAT or `netif__set_forwarding()` is on, so a device on Bruce's access point
can't reach the station's network by default. Changes outlive the app that
made them, until changed back or the interface is gone.

In **Network → Connections**, the **Fixed address** editor offers **Subnet
presets** for wired interfaces and the Wi-Fi access point. A preset fills in a
local IPv4 address and /24 mask. The access point and interfaces using their
own address as gateway get the new address as gateway. Settings take effect
when the user selects **Save**.

**Network → Ethernet → Connection info** shows negotiated link speed and
duplex on the onboard IP101 when the link is up. SDK apps can read the same
settings with `netif__ethernet_link()` even before the interface has an IP.

**Network → Ethernet → VLAN Monitor** shows separate receive counters for
onboard and USB Ethernet. It reports untagged frames and outer VLAN IDs for
802.1Q and 802.1ad frames seen by each driver since boot. It uses each port's
existing receive filter and forwarding configuration. A USB adapter must
pass tags through to the driver to have them counted. The terminal command
`network vlan [eth0|usb0]` and SDK function `netif__vlan_counters()` read the
same counters.

On the T-Display-P4, **Network → Connections → Ethernet bridge** (or
`network bridge on`) forwards Ethernet frames between `eth0` and `usb0`.
The USB Ethernet adapter must accept the promiscuous packet filter. Stop
internet sharing on both ports before bridging them. While bridged, the
ports have no Bruce IPv4 address, and downstream devices obtain leases from
the upstream router. Turning the bridge off or removing the USB adapter
restores the ports' prior IPv4 settings. The bridge has no spanning tree,
so connect it between separate Ethernet segments.

**Network → Network devices** lists local IPv4 neighbors as ARP batches
return. An address can be selected while the scan is still running. Device
information shows the MAC address. It shows hostnames when the local DNS server
or the device answers a reverse lookup, or a recognized DNS-SD service
provides one.
Bruce's DHCP leases also provide names for clients that announced one.
For devices without a name, the list can show the vendor from the built-in
IEEE MAC prefix table. Locally administered addresses and unlisted prefixes
have no vendor label. A recognized device type appears when available.
Device information lists recognized DNS-SD services and checks TCP ports
21, 22, 80, and 443 on the selected device. Printer devices also
offer **Printer capabilities** to query the selected IPP queue for live
status, document formats supported by BruceOS, and advertised options.
The TCP GUI uses the same picker in Client and Port scan. `netif__discover_start()` and `netif__discover_poll()` expose
incremental ARP discovery to apps with the network permission. Discovery
uses one active Wi-Fi or Ethernet interface at a time and searches the
local subnet, limited to Bruce's own /24 on larger subnets. It can miss
sleeping or isolated devices, and cached entries can outlive a peer.

**Network → Printers** browses IPP and IPPS queues on a selected Wi-Fi or
Ethernet link, and accepts a manually entered queue URI. The module uses
`netif__browse_services()` for DNS-SD and queries the selected queue for
its state and supported formats. **Print...** in Files passes the selected
PDF, JPEG, PNG, TXT, or GIF to `printers [path]`. The module confirms the job before
streaming the document, and requires the printer to advertise support for
the supplied format. On JPEG-capable queues, JPG and PNG can be centered
on a white JPEG page and sized as a percentage of the best fit within
the page margins. The size picker previews the page and image before
confirmation. Page proportions follow the queue's default paper
dimensions when available and use A4 proportions otherwise. IPPS uses
the firmware's trusted certificate bundle. JPEG-capable queues can print TXT files laid out
with the built-in bitmap font. The preview shows the first page at the
selected text size, and each page is submitted as a separate JPEG print job.
If verification fails, the user can choose a trusted PEM or explicitly
continue without verifying the printer's identity for the current job.
Failures log the request stage and any available HTTP or IPP status.
An HTTP 426 response on an IPP queue prompts the user to open its matching
advertised IPPS queue or enter the IPPS URI manually.

The Wi-Fi station and access point can run concurrently in AP+STA mode.
Start or stop each from the Wi-Fi menu or with `wifi on`, `wifi off`,
`wifi ap start`, and `wifi ap stop`. `wifi off-all` shuts down both.
The station determines the shared radio channel when it connects. Enable
internet sharing on `ap0` in Network → Connections to route clients through
the active uplink. The generic Wi-Fi address and SSID getters prefer a connected
station, and AP-specific getters expose the hotspot's own address and SSID.

Apps that only need the internet don't touch Wi-Fi: `net__is_online()` is
true while an Ethernet uplink, Wi-Fi or mobile data is up, and `net__connect_start()` /
`net__connect_poll()` first wait up to 15 seconds for mobile data that is
turned on and still connecting (e.g. just after boot), and only then, or
when it is off, join a saved Wi-Fi network (Wi-Fi's own connect, without the
`wifi` permission, since the app picks nothing). Browser, Maps, ssh/sftp and nc use
them; `clock__sync_ntp()` only needs to be online, and a new mobile data link
starts the automatic NTP sync as a Wi-Fi connection does.
CMUX stays on until the modem is turned off. A modem left in CMUX by a reboot
gets 27.010's close-down frame when it does not answer `AT`. The framer is
pure (`cmux.c`) and covered by the `cellular/cmux` selftest.
`BRUCE_CELLULAR_ENABLED` selects `LWIP_PPP_SUPPORT` (IPv4 only, no VJ, about
25 KB of flash), so boards without a modem don't carry it.

### Clock and time

Core keeps the libc system clock in UTC. `clock__get_utc()` reads it directly,
while `clock__get_local()` applies the persisted fixed UTC offset and the
optional manual one-hour DST adjustment. `clock__set_local()` validates a full
calendar value and converts it back to UTC; 12/24-hour format is presentation
policy only. The clock is invalid until its epoch is at least 2020.

`clock__sync_ntp()` performs a bounded SNTP synchronization against
`pool.ntp.org` and reports busy, disconnected, and timeout failures. A station
IP event starts the same synchronization asynchronously only when
`automaticTimeUpdateViaNTP` is enabled. System time is never shifted into a
local epoch, so changing timezone or DST does not rewrite the clock.

The built-in `clock` module provides `show`, monotonic `timer`, and daily
local-time `alarm` actions. `GUI=1 clock` opens the clock face; Select opens its
Timer/Alarm menu and Back exits. Timer and alarm are foreground workflows and
can be cancelled with Back; persistent/background alarms and hardware RTC wake
are outside this initial contract. The built-in `GUI=1 config system clock`
screen and its terminal equivalents configure NTP, timezone, DST, format, and
full manual date/time through the same Core API.

## ELF contract

Every ELF contains a non-loadable `.bruce.manifest` section.  The built-in ELF
loader module reads and validates it before relocation or entry.  The SDK
macro/tool `BRUCE_APP_MANIFEST(...)` emits this section; authors do not
hand-write ELF section attributes.  The SDK build tooling in `native_apps/tools/`
post-processes linked ELF files with `objcopy` to add the section as
non-allocatable and provides template apps in `native_apps/examples/`.
For recovery and compatibility, a valid ELF32 file for the current chip may
still launch when its manifest is missing or invalid. The loader logs a warning
and uses the filename, current Core ABI, an 8 KiB stack, and no predeclared
permissions. Invalid ELF headers and mismatching chip architectures remain
launch errors.

The ELF loader module's process entry is `elf_loader__app_main(void *context)`.
It is started by `app_runner__spawn_loader_process_owned()` when an ELF app is launched.
Like any other program entry, it receives the app path, arguments, permissions,
and GUI context through the spawn parameters and its opaque context struct.
Before relocation, Core streams the source file into a temporary external-memory
object, preferring PSRAM and otherwise using the 512 KiB `swap` partition,
verifies the staged bytes, and exposes a read-only mapping. The loader relocates `.text` in a temporary RAM work buffer
against its final flash address, then writes `.text` and plain `.rodata` to a
process-lifetime executable allocation in `swap`. Writable sections remain in RAM.
Allocations own complete 64 KiB MMU pages, allowing multiple ELF processes to
execute concurrently and their space to be reused after exit.

The manifest is canonical UTF-8 JSON with fixed field order and no
insignificant whitespace.  Permission array order is author-controlled, but
duplicates are invalid.  Required fields are `appName`, `appIcon`,
`coreAbiVersion`, and `stackSize`; `permissions` is optional and defaults to an
empty array.  A complete example is:

```json
{
  "appName": "Example app",
  "appIcon": "<Base64 128-byte bitmap>",
  "coreAbiVersion": 4,
  "permissions": ["wifi", "http"],
  "stackSize": 8192
}
```

- `appName` is the launcher/process-manager display name.  The filename is the
  command identity; there is no `appId`.
- `appIcon` decodes to exactly 128 bytes: 32×32 monochrome, row-major,
  most-significant-bit leftmost.  A 1 uses launcher foreground colour; 0 uses
  launcher background colour.
- `stackSize` is bytes, constrained to 4–16 KiB.  SDK tooling uses 8 KiB by
  default.
- An omitted or empty `permissions` array gives a safe zero-permission ELF
  fallback.
- A Core ABI mismatch is reported by `manifest__inspect_elf()` but is not yet
  enforced with a warning/confirmation dialog.
- The ELF header, not the manifest, is authoritative for architecture; a
  mismatching chip architecture is rejected.

Ed25519 signing is deferred.  Canonical manifest bytes and the ELF
loadable-content hash are the future signing inputs.

Manifest inspection — extracting the `.bruce.manifest` section bytes from an
ELF file, checking `e_machine`, and parsing/validating the JSON — is handled
by `manifest__inspect_elf()` in `core/manifest`, not by the ELF loader
module.  The ELF loader calls it at launch time to read and validate the
manifest.  Other programs (launcher, file manager, terminal) call the
universal `manifest__inspect_path()` to extract raw manifest JSON from any
file format without involving the loader module.

The ELF loader module's `elf_find_sym()` resolves only the documented public
SDK symbol allowlist it maintains.  It never resolves ESP-IDF, private Core,
or arbitrary libc symbols. Standard heap imports (`malloc`, `calloc`,
`realloc`, and `free`) resolve to the process-owned `memory__*` API, while console
imports such as `printf` resolve to routed Bruce stdio. A trusted native app
can still embed a custom allocator, which is unsupported rather than a hard
sandbox violation.

The allowlist also includes the narrow set of GCC floating-point helper symbols
needed by freestanding C applications. These resolve to the firmware's libgcc
implementation and are compiler runtime support, not ESP-IDF or Core APIs.

## Core libraries in /lib

Code too big to keep in the firmware, but used only now and then, lives in
`/lib` as ELF shared objects that Core loads on demand (`core/lib`):
`lib__open(name)` loads `/lib/<name>_<chip>.so` (or `/lib/<name>.so`) with
the ELF loader, or shares the copy already loaded, and `lib__close()` unloads
it with its last user. It goes into executable PSRAM, or, where the ELF
loader can't run code from PSRAM, into swap through the same
`ext_mem_loader__elf_xip_ops` the app loader uses. Swap belongs to a
process, so a library in swap is only shared within the process that loaded
it (another gets `BRUCE_ERR_BUSY`), and every open is a resource of its
process, closed if the process exits first. Process teardown runs those
cleanups with the registry locked, so the list lock is never held across a
registry call; a separate lock serializes loads. A library is Core code, not an app: it imports only the names in
`core/lib/lib_symbols.c` (a little libc and logging), resolved by the ELF
loader's resolver while `lib__resolving()`, and exports one entry point,
`lib_main(void)`, whose return value is that kind of library's API.

`lib__open_core()` opens a library for Core itself: the handle belongs to no
process, so it lives until `lib__close()` (the USB device modes keep
usb_storage loaded after Config exits). It needs executable PSRAM, since a
library in swap belongs to a process.

Core owns playback, decoding, stream ownership, and PCM mixing. The audio
HAL owns the board speaker, buzzer and microphone drivers and the USB Audio
Class host driver. Each board declares its outputs and inputs in its HAL device
table (`src/hal/README.md`). **Config → Audio → Output device** selects a board
output or a connected UAC 1.0 playback interface that accepts 48 kHz, 16-bit
mono or stereo PCM. A board output is remembered; a USB one lasts until it
disconnects, USB Host stops, or the user selects another output.

**Config → Audio → Microphone** selects the input the same way. A USB
microphone may run at any rate, which the HAL converts, so a recording is
always 48 kHz, 16-bit mono. One process records at a time, with the
`microphone` permission: `audio__capture_open()`, `audio__capture_read()`,
`audio__capture_close()`. Without a board microphone or a choice, the first
USB one is used.

The audio codec libraries are the first kind (`core/audio/audio_codec_lib.h`).
`tools/build_libs.py`, run by the firmware build, makes one per decoder of
Espressif's prebuilt `libesp_audio_codec.a` into `<build>/lib`, named
`audio_<codec>_<chip>.so` (e.g. `audio_flac_esp32s3.so`): AAC, ALAC,
FLAC, Vorbis, Opus, AMR-NB/WB, ADPCM, PCM, G.711, G.722, SBC and LC3. It
links each through one relocatable object whose symbols are made local
(hiding them with `--exclude-libs` crashes ld 2.45), with writable `.rodata`
since some codecs keep pointer tables there and the loader copies every
section to RAM anyway, and fails the build if a library imports a name the
table lacks. MP3 stays built in. `audio__file_play()` picks the format by
extension, loads the libraries it needs (any present one is enough, e.g.
Vorbis or Opus for `.ogg`), registers their decoders with
`esp_audio_dec_register()` for the length of playback and refuses a library
built from another `esp_audio_codec` version. The M4A, TS, OGG and WAV
container parsers are built in. Only MP3 and ADTS AAC seek by byte offset;
other formats seek by decoding from the start and dropping audio before the
target. `audio__file_supported()` tells apps (the player) what plays.

## JavaScript contract

The built-in JavaScript loader module evaluates the script and owns its
mQuickJS event loop.  JavaScript timers and `runtime.main()` remain
JavaScript-runtime features; they are not moved into Core.  The loader
allocates VM/context memory with `memory__malloc()`.

The JS loader stages source in external memory before spawning, then transfers
that allocation to `js__app_main(void *context)` with `ext_mem_loader__adopt_image()`.
Staged mappings include a trailing NUL outside their reported image size, as
required by mQuickJS. VM/context memory remains writable internal memory and is
sized adaptively up to the no-PSRAM 100,000-byte legacy target. Like
any other program entry, the spawned process receives the script path,
arguments, permissions, and GUI context through the spawn parameters and its
opaque context struct.

A JS file may start with the same canonical manifest in a comment block.  It
is optional.  An unmanifested script starts with zero grants, uses its filename
as display name, a generic icon, and the mQuickJS default process stack.
Manifest inspection — detecting the leading JS comment block, extracting the
raw JSON, and parsing/validating it — is handled by the universal
`manifest__inspect_path()` in `core/manifest` (raw extraction) plus
`manifest__parse()` (parsing), not by the JS loader module.

Preserve the existing JS surface as much as possible: `wifi.scan()`,
`dialog.choice()`, `display.*`, `runtime.*`, `serial.cmd()`, and similar APIs
remain.  Their bindings are replaced internally to call the public Core APIs;
they are not renamed to a new `bruce.*` namespace.
JavaScript apps may access available module globals through `require(name)` and
use the global monotonic `now()`, cooperative `delay(milliseconds)`, and
upper-exclusive `random([min,] max)` helpers.

`runtime.main()` is retained for now even though optional `app_main(argv)` is
the normal JS lifecycle entry.  `serial.cmd(command)` delegates to the same
`serial_commands`/AppRunner parser and requires `execute`.

## Terminal and stdio sessions

`terminal` is a GUI-by-default built-in. It owns one persistent background
`shell` child, displays the child's captured stdout/stderr, and routes input
bytes to its stdin. Shell variables therefore persist for the terminal lifetime.
Foreground commands displace the terminal and return to it when they exit. Back
terminates the shell before closing. The physical
`serial_commands` frontend runs the same interactive shell language. The
configured ESP-IDF console transport and its input driver remain Core-owned.

Interactive shell input supports insertion and deletion at the cursor, Left,
Right, Home, End, and Up/Down history navigation. The physical console consumes
ANSI/VT100 escape sequences; the GUI terminal translates normalized input events
to those same byte sequences and renders the shell's inline prompt. Non-empty interactive commands
are appended to `/shell_history`. History entries are fetched from storage only
when navigating, rather than retained in a RAM history ring, and the active file
rotates to `/shell_history.old` at 64 KiB. The GUI transcript interprets ANSI SGR
foreground colors and reset/bold variants, strips OSC/control sequences, and
handles erase-screen/erase-line sequences within its bounded transcript. The GUI
terminal forwards character and navigation-key bytes directly to its interactive
shell, which renders and edits its prompt inline with command output just like
the physical console. Interactive children such as SSH use that same terminal.

An ELF app whose manifest sets `"terminal": true` (a stdio/tty program such as
`vi`) is relaunched by the ELF loader inside `terminal` whenever it is started
with `GUI=1` (launcher, Apps list, file manager). The terminal's shell runs it
with `GUI=0`, so shell and serial launches run it directly.

An app can be limited to one GUI instance: built-ins set `single_instance` in
their `bruce_app_descriptor_t`, ELF apps set `"singleInstance": true` in the
manifest. Launching it with `GUI=1` while an instance is running brings that
instance to the foreground and returns its process id instead of starting
another. Launches without a GUI (shell, serial) are unaffected. Core checks
this in `process_registry__create()` under the registry lock; the ELF loader
checks first, before loading the image, so nothing is allocated for a launch
that will be redirected.

The redirected launch's arguments are kept on the running process, a later
one replacing an untaken one, and the app takes them with
`runtime__take_launch_args()` when it is back in the foreground. That is how
`launcher config` opens the settings of a running `bruce_launcher` (or any
ELF launcher), a plain `launcher` start (the launcher hotkey or touch key)
takes it back to its main menu, and `messages <number>` opens a conversation
in a running Messages.

Hold Select on a launcher entry, or touch and hold it, to open its actions.
Configured entries can be renamed, re-iconed, reordered, or deleted. Command
entries also offer command editing. In Reorder, the selected row starts
picked up. Move it with the navigation controls or drag it to its destination,
then select Save. Saved edits reopen the same menu.

The built-in `shell` module owns command-language parsing and execution. It
supports whitespace-delimited words, literal single quotes, expandable double
quotes, backslash escaping, `NAME=value`, `$NAME`, `${NAME}`, `$?`, token-boundary
comments, and left-to-right `;`, `&&`, and `||`. A single bounded pipeline may
feed any external command from `echo` or another external producer, for example
`cat /notes.txt | text`, `cat /notes.txt | text /copy.txt`, or `dmesg | less`.
The producer's output (or the literal `echo` arguments) is buffered in one
`memory__external_alloc()` object -- PSRAM, or swap, or as a last resort plain
internal RAM, per the normal memory__external_alloc() rules -- growing by
doubling as it fills, so a pipeline isn't bounded by the internal heap's
largest free block. The destination is launched with a `--stdin-size N`
argument prefix so it can size its read, the same way any other external
command the shell launches is: in the background, with an explicit `GUI=0`
child overlay so it cannot inherit GUI mode from a graphical terminal. It is
relayed live, byte for byte in both directions, between its own stdio session and the shell process's own routed stdio (i.e. whatever
real terminal the shell itself is running under) until it exits -- which is
what lets an interactive destination like `less` actually be seen and typed
into through a pipe. A destination that wants the physical display, like
`text`, needs the same explicit `GUI=1` a non-piped invocation would; a pipe
target's words aren't scanned for `NAME=value` prefixes, so that can't be
requested as part of the pipeline itself. Its bounded local variables persist
across interactive input and script lines. `export NAME=value` or `export NAME` publishes a value to the
shell process environment, and `NAME=value command` applies only to that
child. Builtins are `echo`, `true`, `false`, `cd`, `set`, `unset`, `export`,
`clear`, `reset`, `exit`, and `help`; bare `help` opens the shell syntax,
built-in, and registered-command index in `less`; other names and absolute/`./`
paths launch through AppRunner in background mode with `GUI=0` and are
synchronously reaped; explicit `GUI=1` selects a foreground GUI launch.
`BG=1` changes the process state but does not turn synchronous shell execution into job control.
The `.sh` loader invokes this built-in for absolute scripts. Command
substitution, globbing, subshells, functions, positional parameters, general or
chained pipelines, and redirection are deferred. Unsupported pipeline forms and
unquoted, unescaped `<` and `>` are explicit syntax errors.

The built-in `text` editor opens `.txt`, `.json`, and `.conf` paths through the
loader registry. It also accepts the shell's exact-size piped stdin handoff,
prompts for a destination when unsaved piped text is saved, and limits editable
content to 32 KiB. `text -r <path>` (`--read-only`) and piped input with the same flag
disable mutation and saving. The editor binds Ctrl+S to save and Ctrl+X to exit,
with both shortcuts shown in its footer; read-only mode exposes only Ctrl+X. Unlike
every other built-in app, it claims the physical display and input directly
(`core_sdk/display.h`/`core_sdk/input.h`) instead of going through stdio.

The built-in BNU command `less <path>` (or piped stdin via the shell's
`--stdin-size` handoff, e.g. `dmesg | less`) is a terminal pager: unlike
`text`, it never touches the physical display. It renders purely through
ANSI/VT100 escape sequences written to its own routed stdio session -- cursor
positioning, erase-display, reverse video, and cursor-visibility, the same
constrained subset `modules/utils/terminal/terminal_ansi.c`'s cell-grid
emulator supports -- so whatever is actually driving that session (the
terminal app, an ssh client, a serial console) renders it, the same way
`cat` or `ssh` do. Content -- capped at 512 KiB, `memory__external_alloc()`-backed
-- is paged with `space`/`b` (or Page Down/Up), `j`/`k` (or the arrow keys),
`g`/`G` for top/bottom, and `/pattern` plus `n` for a forward substring
search; `q` or Esc quits. Navigation re-scans at most a screenful of lines
per keypress rather than keeping a precomputed line index. Long lines wrap by
default; less -S chops them at the terminal width and enables horizontal
scrolling with the left/right arrow keys. CRLF line endings do not show a
carriage-return placeholder. The bare semicolon and period keys also move one
line up and down, respectively. When its stdio
session has no known terminal size (`core_sdk/tty.h`'s `tty__isatty()`
returns false, e.g. read by a plain, non-terminal consumer), it falls back to
dumping its content unpaged, matching real `less(1)`'s behavior when its
output isn't a tty.

The built-in BNU (Bruce is Not Unix) module provides the direct commands
`pwd`, `ls [path]`, `lsblk`, `mount [device] [mount-point]`,
`unmount <target>`, `mkdir <directory>`, `touch <file>`, `cat <file>...`,
`xxd [options] [file]`, `free`, `top`, `shutdown`, and `reboot`. The shell's `cd [directory]` builtin
updates and exports `PWD`; BNU commands inherit it and use it to resolve relative
storage paths independently of libc process cwd. `cat` streams
files unchanged to app-visible stdout. `xxd` streams file or piped input as
canonical hexadecimal/ASCII lines, with configurable columns, grouping,
offset, and length, or as plain hexadecimal. Its line formatter accepts an
explicit source address so a later privileged memory-dump frontend can reuse
it for bounded RAM, PSRAM, or swap reads without exposing raw-memory access
through the ordinary storage command. `free` reports Core-provided internal RAM
and PSRAM heap statistics. `top` reports the same system heaps plus CPU usage,
stack high-water bytes, and tracked heap usage for each Core-managed process.
`shutdown <now|+minutes|HH:MM>` turns the whole board off where its charger
can cut the battery off and nothing is plugged into USB (T-Deck MAX: the
SY6970's ship mode, with touch held in reset first as LilyGO does; the side
button, wired only to the SY6970's /QON, turns it back on after 1.25-2.25 s).
Otherwise it releases a board power-hold latch when present and enters deep
sleep. On USB the battery is never cut off, since it would then stop
charging until the next plug. Its time syntax follows Linux: `now`
shuts down immediately, `+minutes` waits that many minutes, and a 24-hour
`HH:MM` time schedules the next occurrence in local time. `reboot` restarts
immediately.

Core owns bounded, process-owned stdio sessions. A session owner may route newly
created child processes to the session, drain captured output, and enqueue input.
The route is inherited atomically during process creation and becomes the
child's default route for its own children, so a terminal-routed shell passes the
same session to command grandchildren. The owner should clear its launch route
immediately after launch. Session resources are released automatically with
their owner; output overflow drops the oldest captured bytes, while input
overflow returns `BRUCE_ERR_RESOURCE_LIMIT`.

App-visible command output uses `bruce_stdio_write()` or
`stdio__printf()`. These functions write to the calling process's routed
session, or to the physical serial console when no session is routed. Normal
libc `printf()` and Core logging remain diagnostic serial output and are not
captured, preventing unrelated subsystem logs from polluting terminal output.

## Permissions

Permissions are coarse-grained.  The current vocabulary is:

```
http, wifi, bt, gps, rf, input, gpio, ir, rfid, microphone,
hid, execute, process, storage, config, serial, ssh, phone,
coprocessor, network
```

`gpio` includes raw GPIO, I²C, and SPI. `rf` includes Sub-GHz, LoRa, and NRF24. `audio` is not
permission-gated.  Unknown permission names are invalid.

Core exposes `audio__tone(frequency_hz, duration_ms, non_blocking)` for
20-20000 Hz tones lasting up to 60 seconds. It honors the configured sound
enable and volume settings without exposing configuration access to the caller.
The JavaScript `audio` module exposes the same capability as
`audio.tone(frequencyHz, durationMs, nonBlocking=false)`; audio file playback is
not part of the current public API.

Permissions are stored in Core-owned `/config/permissions.json`, keyed only by the
filename including extension and without its path:

```json
{
  "game.elf": { "wifi": 0, "bt": 1 },
  "weather.js": { "http": 1 }
}
```

Files with the same basename deliberately share this decision, even from
different folders.  Use different filenames when separate decisions are
needed.  The file remains simple: there is no source/provenance metadata and
Core never prunes saved grants or denials.

Manifest permissions are a pre-launch request list.  Missing decisions are
shown together, unchecked by default, and saved after the user chooses.  A
permission not declared in the manifest may be requested dynamically on its
first protected API call.  A saved `0` denies immediately without reprompting;
a permissions-management UI is the way to change it.

Built-in module processes are implicitly granted every permission.  External
processes are checked inside each protected Core API.

Prompts are not reentrant: while a task is inside a permission prompt dialog,
any nested `permission__check()` from that same task (e.g. the dialog reading
theme colors through `config__*`) is denied immediately without a second
dialog, so prompting can never recurse.

`http__request()` and `http_server__*` need `http`; neither implies `wifi`. Wi-Fi state control,
credentials, and raw TCP sockets need `wifi`. `input__inject()` needs `input`; process control of
another process needs `process`; starting a built-in command or path needs `execute`.

`http__request()` accepts at most 64 KiB of response body by default. Callers may set
`max_response_bytes` to another non-zero limit. A response that exceeds the selected limit fails
with `BRUCE_ERR_RESOURCE_LIMIT`. Setting `on_response_chunk` delivers body data synchronously as it
arrives instead of retaining it; callback data is borrowed for the callback duration, and the
successful response reports the delivered byte count with a null body. Buffered response bodies
are NUL-terminated, while `body_len` remains authoritative. Core retains at most 32 response
headers and 4096 bytes of header text; omitted excess headers do not fail the request. The retained
headers and buffered body share one process-owned allocation released by `http__response_free()`.

## Dialog and process interaction

`dialog__*` is renderer-agnostic.  `dialog__choice()` displays a GUI choice
for processes launched with `GUI=1`, or a terminal choice such as:

```
1. yes
2. no
pick: _
```

`dialog__choice_ex()` takes `bruce_dialog_options_t`, zero for every default,
so callers set only what they use. Its `style` puts the GUI dialog in a popup
panel (what `dialog__choice()` shows), full screen between a title bar and a
footer bar (with optional right-aligned `footer` text), or inside the system
window: the border and status bar the shell registers with
`dialog__set_window_renderer()`, so app menus match the home screen.
`BRUCE_DIALOG_WINDOW` is the options for just that. Its `layout` is a list of
rows or a grid of icon tiles (the home screen's grid layout is this grid).
The renderer derives how many rows fit from the space left and the row
height. Terminal rendering ignores these options. Each choice has a display
`label`, a stable semantic `value`, and optional `icon_name` and `right_text`
metadata. GUI uses `icon_name` with the built-in icon registry and right-aligns
`right_text`; terminal output appends `right_text`. GUI labels that exceed
their available width use a single `>` overflow marker while idle and scroll
horizontally when selected so their complete text remains accessible. Callers
retain the selected index for locating the selected row, then branch on its
`value` rather than its position.

The same options add, without separate functions: a `poll` callback the GUI
dialog calls at a requested interval while it stays responsive, whose cleanup
always runs after a validated call returns, so work such as a radio scan can
be cancelled when the user backs out (GUI only); a search, where a `query`
line replaces the message, printable keys append to the caller-owned query,
Backspace/Delete remove from its end, and the choices are filtered on every
change to those whose label contains the query, ignoring case, with
`out_selected` always an index into the unfiltered choices (a terminal lists
every choice); long press reporting; and `out_key`, which returns a printable
key the dialog doesn't use. The launcher's command palette
(`bruce_launcher_app.c`) is a search: it flattens the menu tree into one
searchable choice list instead of rendering its own.

app_runner records the initial `GUI` environment request in process-local
storage before launch-time permission checks. A background serial-monitor-style
process decides its own behavior; there is no separate dynamic process
interaction-mode API.

Retain the JS `dialog.message`, `info`, `success`, `warning`, `error`, and
`choice` APIs as wrappers.  Keep `dialog.pickFile()` as a Core renderer-neutral
API: it requires `storage` and hides `/config/bruce.conf` and `/config/permissions.json`.
Do not migrate `dialog.viewFile()`.  `dialog__create_text_viewer()` returns an
opaque viewer ID with draw, scroll, set-text, text-size (1..8), and close
operations; it is a tracked resource.

## Memory and resource ownership

ELF apps never receive libc `malloc` or `free`.  They use
`memory__malloc()`/`memory__calloc()`/`memory__realloc()`/`memory__free()`.
Writable ELF sections, loader bookkeeping, and JS VM/context memory remain
process-owned RAM allocations.

Large read-mostly payloads use `memory__external_alloc()`. It prefers PSRAM and
falls back to complete 64 KiB pages in `swap`; it never places payload
bytes in internal RAM. External objects are opaque handles rather than writable
pointers. `memory__external_write()` supports PSRAM writes and flash-sector
rewrites, `memory__external_map()` exposes a read-only pointer valid until
release, and `memory__external_free()` releases the object without zeroing its
contents. Core records every object in the owning process resource registry.
Boot starts with an empty in-RAM swap allocation table, and free only unmaps and
marks pages reusable. Stale flash is erased lazily when those pages are next
allocated, as required by flash write semantics.

The process-protected, read-only `memory__get_layout()` diagnostic snapshots
ESP-IDF internal/PSRAM heap blocks and Bruce's exact swap extents without
allocating. Heap blocks created through `memory__malloc()` identify their
owning process; occupied blocks from ESP-IDF, libc, Core, or third-party code
that bypass that allocator are deliberately reported as untracked. The
`free -m` terminal view renders each disjoint allocator region as its own
address-bounded proportional map, labels it as DRAM, D/IRAM, IRAM, RTC fast RAM,
PSRAM, or swap, and then prints an ownership table.
The built-in-only `memory__read()` performs bounded diagnostic reads:
RAM/PSRAM must remain inside one ESP-IDF heap block, while swap offsets
must remain inside one active external object, never a free page. It rejects
external ELF/JS/WASM callers regardless of their manifest permissions and is
not present in the ELF symbol table. The built-in
`memorydump <int|psram|swap> <address> [length]` writes those bytes unchanged
to stdout for pipes or redirection; `memorydump -x ...` reuses BNU's xxd line
formatter for direct terminal inspection. An omitted length means the remainder
of the containing heap block or active swap object, never subsequent blocks.
`memorydump -a` walks every heap block in address order (or every active swap
object); binary mode concatenates payloads and therefore does not preserve
address gaps. `memorydump -a -x -o` adds per-block state, process owner,
requested size, and block size headers while retaining physical addresses in
the hex lines.

Every process record owns one universal resource registry, and one FreeRTOS TLS
pointer associates the current task with that record. Core services register
opaque handles and Core-owned cleanup callbacks for memory,
files, sockets, viewers, radios, and similar resources.  Apps cannot register
arbitrary callbacks.  At normal exit or kill, Core reads the registry before
the process disappears and cleans resources in reverse acquisition order.
External-memory operations use a process guard, so force-kill closes new
operations and waits for any operation holding the external-memory lock to
leave its guarded section before deleting the task.

## Bluetooth

Bluetooth Core owns the single ESP-IDF controller and host instance: Bluedroid
on the classic ESP32, NimBLE on every other target.
`bluetooth__scan_ble()` performs a bounded, synchronous BLE advertisement scan,
deduplicates devices by address, and returns Core-independent result records in
descending RSSI order. Bluetooth APIs require `bt`; built-in apps receive that
permission implicitly.

On NimBLE central builds, select a device in Bluetooth → BLE scan and
choose Connect. Core opens one system-wide outgoing link and checks for
the HID service when the caller has input permission. For HID peers it
requests encryption and bonding through NimBLE Just Works if needed.
Core reads the full HID Report Map and checks the Report Reference for
each notifying Report characteristic (up to 16). It can subscribe to a
keyboard and a gamepad on the same connection. The keyboard collection
must open the map and send eight-byte input reports. Gamepads and joysticks
use the same descriptor parser as USB HID. Their input report must include
both X and Y. Core matches its report ID, decodes buttons, D-pad, sticks
and triggers where present, and releases buttons and centers axes on
disconnect. The link snapshot's `gamepad` flag indicates a subscription,
even when the keyboard is also active.
Other devices can stay connected without providing input. Use Input Bridge
→ Bluetooth on a second BruceOS device to advertise as Bruce Keyboard.

`bluetooth__connect()` starts setup. Poll `bluetooth__link_status()` for
progress, detected mode and the last error. Leaving Scan keeps the link
alive. Reopening Scan offers Disconnect, which releases held keys and
retains the pairing. Forget device removes only the selected peer's keys
and disconnects that peer. The scan list includes saved identities from
`bluetooth__bonded_devices()` even when those peers are offline. Paired
identifies a live scan result matched to a bond. Saved marks an address
absent from the results. Connecting to a saved address starts a 2.5-second
passive scan for connectable advertisements matching that identity,
including resolvable private addresses. No match returns
`BRUCE_ERR_NOT_FOUND` and keeps the pairing. Builds
without NimBLE central support keep the advertisement viewer.

The terminal accepts `bluetooth connect <address> [public|random]`,
`bluetooth status`, `bluetooth disconnect`, `bluetooth bonded` and
`bluetooth forget <address> [public|random]`. The explicit `pair` and
`keyboard` commands remain available for pairing only or requiring keyboard
support. JavaScript's `require("bluetooth")` provides `scan()`, `bonded()`,
`connect(address, type)`, `disconnect()` and `forget(address, type)`. Use
the numeric type from the scan or saved record. Connection requests return
zero when accepted or a negative Core error. Poll `status()` for idle (0),
connecting (1), pairing (2), discovering (3), ready (4), closing (5) or a
negative error.

On NimBLE central builds, Explore services opens a process-owned GATT
session on the ready link. One process can browse up to 96 primary services
and characteristics combined, read values up to 512 bytes and watch six
characteristics. The eight-entry notification queue drops the oldest entry
when full. Closing or exiting requests restoration of changed subscription
descriptors and keeps the link alive. Disconnect invalidates the session.
HID input reports are reserved for Core. Explorer displays write capability and offers named profile actions.
The generic SDK operation `bluetooth_gatt__write()` sends up to 20 bytes
without response on a compatible characteristic. JavaScript exposes
`write(index, bytes[, followUp, delayMs])` using Uint8Array values. One
optional same-length follow-up per session can be renewed on the same
characteristic. The BLE host attempts it on expiry or session close and
discards it on disconnect. A successful local write does not confirm delivery.

Device protocols live in Bluetooth modules. The IDÅSEN profile matches
the control and position services and their characteristic properties.
It uses fresh height feedback, a 350 ms Stop follow-up and explicit Stop
on release. GUI movement requires a new Select hold, capped at eight
seconds per hold. Presets stop within a nominal 0.5 cm tolerance or on
crossing the target. The app stores presets per address and offers to
reconnect the last opened desk. Reconnecting never starts motion.

Use `bluetooth explore` for current indices, `bluetooth explore <index>`
to read, and `bluetooth monitor <index>` to stream updates. JavaScript
`services()` opens the session and returns a flat array. A service's
`service` field equals its index. Each characteristic references its parent
and includes `uuid`, `properties` and `restricted`. Use `read(index)`,
`watch(index, true)`, `next()`, `watch(index, false)` and `close()`.
Reads and updates return `{index, hex}`. An empty queue returns `null`.
The SDK exposes these operations in `core_sdk/bluetooth_gatt.h`.

BLE Remote lists up to 12 saved readouts for the connected address and
address type. Matching requires service UUID, characteristic UUID and
value handle. An address or database change can require adding a readout
again. The GUI monitor shows the last 16 changes and appends them to
`/BruceBLE/monitor.log` only on Save log. Timestamps are uptime in ms.

Classic HID hosting is exposed separately through `bluetooth_hid_host__*`. It is
available only when the SoC and build support Classic Bluetooth and otherwise
returns `BRUCE_ERR_UNSUPPORTED` (notably on ESP32-S3). One Classic HID keyboard
or gamepad may be connected at a time. The connection belongs to the process that
opened it and closes during process cleanup. The `bluetooth_hid_host` built-in can
remain in the background while its device feeds the foreground app.

Keyboard boot reports become key press/release events, including normalized
navigation, Select, and Back codes. Common gamepad reports expose four signed
axes, a hat mapped to directional events, and twelve stable button codes through
the public input vocabulary. Descriptor-specific report layouts that do not
match that common format are not guessed. All accepted HID reports enter Bruce
only through `input__inject()`; modules never receive ESP-IDF Bluetooth handles.

The other way around, `bluetooth_hid_device__*` makes Bruce a Bluetooth LE
keyboard, mouse, gamepad and media keys on NimBLE targets (`core/bluetooth/bluetooth_hid_device.c`). Its GATT
services are added when the stack starts, since the host takes none later, but
Bruce only advertises between start and stop, for the one process that started
it. Pairing needs no code. NimBLE holds the pairings in RAM; Core copies them to
the `bt_keyboard` NVS namespace, so no sdkconfig option is needed. The
`input_bridge` app types through it or over USB, sends media keys (`--keys media`,
the launcher's Bluetooth > Media Commands), and forwards a touchscreen as a touchpad and,
over Bluetooth, a keyboard, mouse or gamepad plugged into Bruce. The media keys are report 4,
after the others: a host paired before it must forget Bruce and pair again to see it.

## USB modes

The ESP32-S3 has one USB PHY, so the port does one thing at a time
(`core_sdk/usb.h`, `core/usb/usb.c`; Config > USB Mode, `config usb mode
<name>`). `usb__set_mode()` stops the current mode and starts the next;
`usb__set_boot_mode()` remembers it in the config (`usb.bootMode`), and
`usb__init()` applies it at boot once storage is mounted. Host is never
remembered: it powers the port from the battery.

| Mode | Name | Who controls whom |
|---|---|---|
| `BRUCE_USB_MODE_CONSOLE` | Serial (default) | USB Serial/JTAG console |
| `BRUCE_USB_MODE_HOST` | Host | a USB keyboard, mouse or gamepad controls Bruce (below) |
| `BRUCE_USB_MODE_DRIVE` | USB Drive (SD Card) | a computer owns the SD card as a mass-storage drive |
| `BRUCE_USB_MODE_MTP` | MTP File Transfer | a computer browses internal storage and the SD card |
| `BRUCE_USB_MODE_HID` | HID BadUSB | Bruce types and clicks on a computer |

Drive, MTP and HID run on TinyUSB (`components/esp_tinyusb`, Espressif's
`esp_tinyusb` 3.0.1 vendored and patched, see its `BRUCEOS.md`), driven by
`core/usb/usb_device.c`, each with its own descriptors and PID (Espressif VID
0x303A) so a computer keeps one driver per mode. No mode keeps a CDC serial
console; the console comes back (`usb_new_phy()` with
`USB_PHY_CTRL_SERIAL_JTAG`) when the port returns to Console.

TinyUSB itself and HID are in the firmware. MSC and MTP (~35 KB) are the
**usb_storage** library in `/lib` (`core/usb/usb_storage_lib.h`):
`components/usb_storage_lib` compiles them with `BRUCE_USB_STORAGE_LIB`, the
firmware never links that archive, and `tools/build_libs.py` turns it into
`<build>/lib/usb_storage_<chip>.so`. Starting Drive or MTP loads it with
`lib__open_core()`, a Core-owned handle that outlives the app that switched
modes, so it needs executable PSRAM; boards without it don't offer Drive or
MTP. The library's class driver reaches TinyUSB through
`usbd_app_driver_get_cb()`, and its endpoint buffers come from internal RAM,
since USB DMA can't reach PSRAM. A missing library is
`BRUCE_ERR_NOT_INITIALIZED`; the library is unloaded when the mode ends,
after TinyUSB is uninstalled.
- **Drive:** `storage__sd_lend()` unmounts the SD card's FAT and hands the
  initialized card to TinyUSB MSC with automatic remounting off: the computer
  alone writes the filesystem, and the card is absent in Bruce
  (`storage__sd_mount()` refuses meanwhile). Refused with
  `BRUCE_ERR_BUSY` while a file on it is open. Leaving the mode calls
  `storage__sd_reclaim()`, which remounts it; eject on the computer first.
- **MTP:** files, not blocks, so nothing is unmounted and Bruce keeps using
  them. Storages: "Internal" (LittleFS, the VFS root, as `/`) and "SD card".
  The patch's `space` hook sizes LittleFS (upstream knows only FATFS) and its
  `hidden` hook drops other filesystems' mount directories (`/sdcard`, extra
  partitions) from the internal listing.
- **HID:** one interface, report IDs 1 keyboard, 2 mouse, 3 consumer (media
  keys). `usb__hid_type()` types US-layout text (`core/hid/hid_text.c`, the
  reverse of `hid_keyboard.c`, checked by the hid-text selftest);
  `usb__hid_leds()` returns the LEDs the computer set. Tools built on it
  (BadUSB scripts, a remote keyboard, a presentation clicker) are apps.
- **Power:** while in Drive, MTP or HID the chip doesn't light-sleep
  (`device__chip_reason()` "usb drive"/"usb mtp"/"usb hid"), or a computer
  plugged in later would not be answered.

### USB host

`device__usb_host_start()` (`core/usb/usb_host.c`; Config > USB Mode > Host, `config usb host [on|off]`) turns the USB port into a host. Boot-protocol keyboards and mice can use every boot interface on the same device, each with its own interrupt endpoint and key state.
Gamepads (`core/hid/hid_gamepad.c`) are HID interfaces whose report descriptor
has a gamepad or joystick, read by that descriptor, and Xbox ones, whose class
is their own: Xbox 360/XInput (0xFF/0x5D) and Xbox One and later (0xFF/0x47).
They send the same button events as a Classic Bluetooth gamepad. Buttons go out
as their report comes; sticks and triggers only from the host task's loop, since
reports come up to 1000 times a second. What the input queue has no room for is
sent again, so no release is lost.
It refuses with `BRUCE_ERR_BUSY` while a USB device mode holds the port. Where a charger chip can power the port (`hal_charger_set_otg()`: the SY6970's
boost, which the T-Deck MAX enables with its OTG pin pulled high) it does so,
and refuses with `BRUCE_ERR_BUSY` while a computer or charger is plugged in:
the SY6970 leaves its boost only above 6 V, so it would push 5 V against them.
Other boards with USB OTG (the Cardputers) have Host too but put no 5 V on the
port: the device needs a powered hub or its own power.

- **Session:** a task installs ESP-IDF's USB host library (`espressif/usb`),
  which moves the ESP32-S3's USB pins from the USB serial console to USB OTG,
  claims the keyboard's boot interface, asks for the boot protocol and reads
  its interrupt endpoint. Reports go through `core/hid/hid_keyboard.c`, the
  same translation Bluetooth keyboards use (each keyboard with its own keys
  down), into `input__inject()`.
  The device connection banner shows a snapshot of the controller's allocated
  and total host channels from `hal/hal_usb.c`.
- **Config > USB > USB Host devices** starts Host mode on entry and lists
  enumerated devices, including hubs, with their USB addresses, vendor/product IDs and the controller's
  channel usage. The list refreshes automatically while open. Each row shows
  the channels allocated to that device. The ESP32-S3 has eight hardware
  channels. Each device uses a control channel, and each claimed non-control
  endpoint uses another. Whatever asks for one with none left, `hal_usb.c`
  counts it, and the host task notifies "Not enough USB channels" for all of
  them; drivers leave that case to it (`usb_host__out_of_channels()`) and
  optional claims take theirs back (`usb_host__ignore_refusals()`).
  A device plugged in directly that fails to identify itself is reset and
  asked again up to three times; then the host task notifies the stage that
  failed, which ESP-IDF only logs.
  Device rows show icons by type. `Release device` gives up the interfaces
  Core claimed for HID input or Ethernet. `Eject drive` safely unmounts a
  USB drive. After either action succeeds, the row shows `Released` until
  the device is unplugged. The control channel remains allocated until then.
- **Mouse** (`core/pointer/pointer.c`): a mouse is a finger. The left button
  is a touch where the pointer is (press, drag, release), so every app that
  takes touch takes the mouse with no change; right is Back, middle Select,
  the wheel Up/Down. Moving it counts as input for dimming. The pointer is an
  8x12 arrow in a Core-owned overlay with a see-through colour
  (`display__overlay_set_image()`: overlays skip pixels of their key colour
  when they are composed). To stay cheap, reports only add up the movement:
  the overlay moves, and a drag is sent, at most every 30 ms (150 ms on
  e-paper, where each move is a partial refresh), repainting just the old
  and new 8x12 boxes, and the pointer hides after 3 s still.
- **USB hubs** keep Host mode available while a hub is attached. Built-in
  USB drivers handle supported downstream devices, including a keyboard
  and a USB Ethernet adapter in the same session. ESP-IDF does not support
  transaction translation, so a hub running at high speed can only serve
  high-speed downstream devices. On boards with a high-speed host PHY,
  `CONFIG_BRUCE_USB_HOST_FULL_SPEED_ONLY` allows low- and full-speed devices
  behind a hub by limiting the whole port to USB full speed. The hub's HDMI
  output is outside USB Host.
- **USB drives** mount independently as usb0, usb1 and usb2 at `/usb`,
  `/usb1` and `/usb2` when the controller has enough host channels.
  `unmount usb1` ejects only that drive and refuses while it has an open file.
  The default FAT configuration reserves four volumes for the SD card and
  three USB drives.
- **USB Ethernet** uses one adapter exposing CDC-ECM or CDC-NCM (Android
  USB tethering on many phones is NCM; RNDIS is not supported). NCM frames
  travel one per transfer block, at most 2048 bytes each way. In Host mode, plug in
  the adapter and connect it to a network with DHCP. Bruce reports the
  assigned IPv4 address. The `USB_ETH` interface shares the Core network
  stack, so transport-neutral apps such as HTTP clients can use it with
  Wi-Fi off. Ethernet has higher default route priority than Wi-Fi station.
  When USB host channels run out, input devices can use the Ethernet
  adapter's optional link-notification channel. An enumerated serial adapter
  also reserves that channel until it is removed. Ethernet traffic continues.
  Cable changes may go unreported while notifications are paused. Adapter removal
  always brings the Ethernet route down. Known RTL815x
  adapters can select a secondary USB configuration for ECM when
  `CONFIG_USB_HOST_ENABLE_ENUM_FILTER_CALLBACK` is enabled. Adapters whose
  ECM configuration is discovered after enumeration need to be replugged.
- **End:** 15 seconds without a usable device or hub, or an explicit
  `device__usb_host_stop()`. The idle window also lets a hub re-enumerate
  after a brief disconnect. The task frees the host library, gives the pins
  back to the console (`usb_new_phy()` with `USB_PHY_CTRL_SERIAL_JTAG`; the
  library's uninstall doesn't) and turns the boost off. Nothing checks for a
  device otherwise, so the battery only powers the port when asked.
- **Power:** the chip doesn't light-sleep during a session (`device__chip_reason()`
  "usb host"). While boosting, the 1 s charger poll resets the SY6970's
  40 s I2C watchdog; if Bruce hangs, the chip goes back to its defaults, boost off.

## Input, display, storage, and Config

Core owns the normalized event loop and initializes it before starting apps.
The resident `input` module owns board input polling, keyboard decoding, and
hotkey dispatch, and injects normalized events through `input__inject()`. Both
the Cardputer GPIO matrix and Cardputer ADV TCA8418 FIFO are normalized into
the same 4x14 key state before modifiers, navigation chords, and hotkeys are
decoded; the TCA8418 bus is opened through the public Core I2C API.
Physical buttons, touch, keyboard, and encoder input go only to the effective
foreground process. Blocking reads carry an event-loop foreground epoch and are
revoked immediately on handoff, including an A-to-B-to-A transition. Timeout
budgets span internal wakes. `input__inject()` accepts a normalized event with type, action,
code, value, timestamp, and source process ID, allowing Bluetooth, GPIO, and I²C
adapters to feed the same pipeline.

Raw GPIO is exposed through `gpio__configure()`, `gpio__read()`, and
`gpio__write()`. Modes and pin capabilities are validated against the selected
SoC, and every public operation requires `gpio`.

I²C master buses are opened with `i2c__open()` using an explicit or
automatically selected controller, SDA/SCL pins, clock, and pull-up policy.
Compatible opens share one Core-owned hardware bus. Handles are process-owned,
close automatically, and support 7-bit probe, write, read, and repeated-start
write/read transactions of at most 4096 bytes. Reserved addresses outside
0x08 through 0x77 are rejected. A probe NACK is `BRUCE_OK` with `present=false`;
transaction NACK is `BRUCE_ERR_NOT_FOUND`.

SPI devices are opened with `spi__open()`. One on the wires of a board.c SPI
bus joins that bus; otherwise it gets a host board.c doesn't use, `SPI3_HOST`
first, or `BRUCE_ERR_BUSY` when there is none. The first device selects the
SCK/MISO/MOSI tuple; additional devices may attach while that tuple matches
and have independent CS, mode, and clock settings. Device handles are process-owned, close automatically, and allow
bounded full-duplex transfers of at most 64 bytes without DMA. Core hardware drivers
use trusted private GPIO/bus entry points so their capability-specific
permission remains authoritative.

Display Core supports buffered and direct rendering, selected at boot by
`displayBufferedRendering` in `/config/bruce.conf` (default true). Buffered mode owns
one RGB565 framebuffer. Direct mode allocates no retained framebuffer and
streams clipped primitives through a quarter-screen DMA staging buffer to the
ST7789 as they are drawn. The 16,320-byte staging buffer reduces persistent
display pixel memory by 48,480 bytes. Transfers run synchronously in
the caller's task: in buffered mode `display__present()` pushes the viewport rect to the panel before returning.
Locking is two-tiered so unrelated processes' draws never block each other:
a short-lived registry lock guards only structural state (the process/overlay
tables, viewport and visibility transitions, frame leases), while each
process's viewport and each overlay's private buffer has its own lock, held
only for the duration of one draw primitive on that surface. Two processes
(or a process and an overlay) with disjoint regions -- guaranteed by the tile/
overlay model, checked under the registry lock -- can therefore draw and even
present concurrently; only the actual panel DMA transfer and teardown are
still serialized, via a separate transfer lock, since there is one physical
bus. The registry lock is the exception when a transfer's rect is covered by
a visible overlay: compositing reads that overlay's live rect and pixel
buffer directly (there is no cheap self-contained snapshot to take first, as
there is for the process/tile framebuffer case), so the registry lock stays
held for that transfer's whole duration rather than being released around
it, blocking other processes' draws for as long as presenting that one
region takes. GUI processes draw in local coordinates into a fullscreen
foreground viewport, one of up to four launcher-assigned non-overlapping
tiles, or a hidden zero-sized viewport. `display__begin_frame()` leases the
viewport through the completion of `display__present()`; tile rows are packed
into a shared DMA scratch row buffer. In direct mode drawing is progressively
visible, `display__present()` completes the viewport lease, and framebuffer
snapshots and pixel readback return `BRUCE_ERR_UNSUPPORTED`. A full-screen
buffered `display__present()` with the default configuration streams the framebuffer directly over DMA
(`displayDmaFramebuffer` in `/config/bruce.conf`, default true); any partial rect,
overlay composition, or a `false` setting falls back to row-packed transfers.
Text and cursor state are process-local, rotation is global, and no resize event is
emitted. Drawing primitives include circular arcs whose zero
angle is at six o'clock and increases clockwise.
`display__draw_bitmap_scaled()` blits a 1bpp MSB-first bitmap of any size into
a destination rectangle with nearest-neighbor scaling and transparent clear
bits, using only integer math, and is the preferred way to draw filled icons.

Any process may also create an overlay (`display__overlay_create()`): a
small, opaque, always-on-top drawing surface with its own private pixel
buffer, positioned in absolute screen coordinates and composed into every
subsequent flush -- into transfer scratch rows in buffered mode, painted
directly after the underlying content in direct mode -- so it never touches
another process's framebuffer region and never needs the registry lock's
structural involvement beyond its own create/show/hide/move/destroy calls.
`display__overlay_begin()`/`display__overlay_end()` bracket a drawing session
during which the normal `display__*` primitives (and `display__width()`/
`display__height()`) target the overlay's own buffer instead of the caller's
viewport. Only the owning process may draw into, move, show, hide, or destroy
its overlay; an overlay is destroyed automatically when its owner exits.
Overlays composite in creation order with no explicit z-order or
transparency key in v1 -- an owner that wants a border or background paints
it itself. `display__screen_width()`/`display__screen_height()` expose the
physical screen size (independent of the caller's own viewport, which an
overlay owner commonly doesn't have) for positioning one.

Icon Core stores a small set of built-in 24x24 Material Design Icons as
pre-rasterized 1bpp bitmaps (72 bytes each, MSB-first) in read-only firmware
memory — the cheapest filled-icon representation: no parsing, no floating
point, no working RAM at draw time. `icon__get(name)` returns a Core-owned
`bruce_icon_t` (never free it) for recognized names `wifi`, `ble`, `remote`,
`handheld`, `folder`, `files`, `terminal`, `clock`, `settings`, `selftest`,
and `apps`. Unknown names and `NULL` return `NULL`. The intended consumer is
`display__draw_bitmap_scaled()`; the bitmaps are generated from the MDI source
assets at development time.

Image Core decodes JPEG, PNG, and the first GIF frame from memory or a Core
storage path into an owned RGB565 `image_bitmap_t`.
`image__bitmap_resize()` creates another owned bitmap fitted within caller-
supplied bounds without upscaling; Core chooses its backing store, currently
using `memory__external` so retained resized images do not consume a large
contiguous internal-heap block.
`image__get_bitmap_from_memory()` and `image__get_bitmap_from_file()` optionally
fit without upscaling, preserve aspect ratio, and composite transparency over a
caller-selected background. The owner draws with `image__draw_bitmap()` and
must call `image__bitmap_release()` afterward. Drawing centers relative to
caller coordinates, updates the active render target, and leaves frame
presentation to the caller. `image__draw_from_path()` is a convenience operation
that decodes, draws once, and releases the bitmap. The image loader registers `.jpg`, `.jpeg`, `.png`,
and `.gif` case-insensitively; its viewer fits, centers, presents, animates GIF
frames, and remains open until input. File manager image viewing and
terminal/serial direct paths use this same loader. Callers can independently
open, draw, increment (looping at the trailer), and close an animated GIF with
the `image__gif_*` API; drawing reports the current frame delay and leaves
presentation to the caller. `image__gif_open_memory()` borrows encoded bytes
until close and composites directly into a fitted canvas. `image__gif_frame()`
returns a borrowed view of the current frame and its delay.

HTML Core (`core/html`, `core_sdk/html.h`) is a small, hardware-independent
streaming extractor, not a DOM: it is fed HTML a chunk at a time (directly
from an `http__request()` `on_response_chunk` callback, so a page's raw
markup is never buffered whole) and reports a fixed vocabulary of content
events -- text runs, link/heading boundaries, image references, line/paragraph
breaks -- through a caller callback, entity-decoding and whitespace-collapsing
text and resolving `href`/`src` values to absolute URLs against a base URL as
it goes. Element `id` attributes are surfaced as anchor events so streaming
consumers can retain document positions without building a DOM.
`html__resolve_url()` is also exposed standalone. An unrecognized tag
(`<span>`, `<div class=...>`, and the like) is simply transparent: it
disappears and its content flows into the surrounding text rather than being
special-cased, which is what keeps a consumer from needing its own tag
stripper. `<script>`/`<style>` content is skipped entirely. Any module wanting
"the readable content of a web page" -- not just the built-in `browser` --
can reuse this without Core's cooperation.

The built-in `browser` app is a Lynx-style text browser with inline images.
It owns no HTML/URL parsing of its own: `modules/browser/browser_page.c`
streams a fetched page through `core/html` directly into a flat
`browser_document_t` (`modules/browser/browser_document.c`) of text/link/image
items over a shared text pool, capped and truncated rather than unbounded.
`modules/browser/browser_layout.c` is a pure word-wrap pass with no display
calls, reused both to draw and to measure content height/a link's on-screen
position; `modules/browser/browser_render.c` is the only file that calls
`core_sdk/display.h`, drawing the top URL/back-forward chrome bar and the
current scrolled page, highlighting the selected link. Selecting or tapping
the URL bar opens Favourites with Cancel, Enter URL, the Bruce homepage,
Bruce Wiki, Bruce Forum, Bruce App Store, ESP-IDF documentation for ESP32
and Hackaday. The `g` shortcut and Go to URL in the page menu open
the editor directly.

For `bruce.computer/appstore`, the browser streams the official App Store
release catalog and groups full-width cards by category. Cards show the app
name, author, version and a description preview. Visible logos load one at
a time through the image cache, with the app initial as a fallback. The
hamburger menu jumps to category headings. Selecting a card opens a detail
panel with its logo, author, version, paged description and Cancel and
Download buttons. Download reads the official release metadata and streams
files at the specified commit to temporary storage. Single files are saved
directly in `/Downloads`, and multi-file releases are bundled as ZIPs there.
Existing downloads are preserved. Downloads can be cancelled during transfer
and are never installed or run automatically. The catalog URL stays in history.

The browser replaces
navigation regions with one compact header. It fetches the site logo in the
background and shows the page title as a fallback. Selecting the hamburger
button or pressing `n` opens a navigation popup. Nested navigation sections
and lists appear as folders. Back or Escape inside a folder returns to its
parent with that folder highlighted. Cancel at the top level leaves the page
and scroll position unchanged.

Tap plain content or press Select with no target highlighted to open the
page menu. Holding a link or image for 500 ms opens the same menu. A short
press still activates the target. The menu offers URL entry, navigation,
text selection, zoom and reload. In text selection, tap the first and last
words or use the directional controls and Select to mark each word. The
second mark copies the range to the clipboard. Tap the top bar or press
Back or Escape to cancel selection.

Other inline images load on Select through a bounded per-URL cache
(`modules/browser/browser_image_cache.c`). The encoded download limit per
image is 2 MiB with PSRAM and 256 KiB without it. A failed manual load
shows a notification, including when the cache remembers the failure.
Static images are decoded and fitted once. Loaded animated GIFs loop while
visible, using their frame delays with a 20 ms minimum and a 100 ms default
for zero delay. Offscreen GIFs stop advancing. Save and Copy use the original
encoded file. Redraws borrow the fitted RGB565 pixels directly. Up/Down navigate directly among visible
links, treating a wrapped multi-line
link as one target; when no target is visible in that direction they scroll
one rendered row, and only scroll within a selected link to reveal a clipped
part. Left/`b` and Right/Space page-scroll; Backspace and Delete navigate
history backward and forward (`modules/browser/browser_history.c`, a plain
array with a current-position cursor), doing nothing at the respective history
edge. Escape from the normal page view closes the browser, `[`/`]` jump to the top/end of the
page, `i` shows the complete browser key reference, `g` opens a
`dialog__text_input()` URL bar, and Home returns to the configured home page
(`bruce.computer`).

The transient notification banner is not special-cased in Core at all: Core
only knows about the generic overlay primitive above. `notification__push()`
and `notification__dismiss()` (unrestricted, last-writer-wins; text is copied
into fixed storage and duration is clamped to 250 through 30000 ms) are a
thin mailbox in `core/notification` -- a depth-one queue any process may
write to, always returning immediately. The one built-in reader is
`modules/notification`'s background service, started at boot like the
launcher or input service. `notification__post()` adds a built-in icon's
name and a title to the text (`notification__push()` is it without them):
the banner is a card in the bottom-right corner with a bar in the theme's
primary colour, the icon, the title in bold and the text under it (wrapped to
two lines), and a console line reads "title: text". The service renders it
using only
`display__overlay_*`/`display__draw_*`, the same public primitive any other
app has. Because rendering is just another consumer of `display__overlay_*`,
a user who wants a different notification UI does not need Core's cooperation
at all: they can ignore `notification__push()` and drive their own overlay
directly from a JS or ELF app instead. Push/dismiss repaint the overlay rect
immediately unless a frame is mid-flight over it, in which case it appears on
that app's next `display__present()`; the service hides the overlay once its
duration elapses. Dismissal cannot restore direct-mode panel pixels without a
retained framebuffer, so the underlying application removes it on its next
redraw, same as before.

The unrestricted status-icon service is a separate runtime-only global keyed
registry. Any process may replace or remove any key, including one created by a
different process. Entries survive producer exit, list in lexicographic key order,
and every effective mutation increments a revision. Core never renders these
1bpp icons or reserves a status bar; the launcher and interested applications
list and draw them themselves. `status_icon__get()` lets a renderer copy one
lexicographically indexed icon at a time when a full registry snapshot would
be too large for its task stack. `status_icon__push_named()` scales a named
built-in icon proportionally into the status-icon bounds before publishing it.
Wi-Fi publishes the `core.wifi` icon after a
station obtains an IP address and removes it when that station disconnects.

`storage` grants access to Core `storage__*` APIs.  Public file handles are
opaque IDs and are closed automatically at process teardown.  The only v1
protected paths are `/config/bruce.conf`, `/config/permissions.json`, and their atomic-write
temporary files; all other mounted paths are usable by a storage-granted app.
`storage__mkdir()` creates one directory at a time through the same path and
permission policy and succeeds when that directory already exists. Public
remove, same-volume rename, and volume-usage queries enforce the same normalized
path and protected-configuration policy.

Every app has an appdata folder for its files, `/appdata/<app>` on internal
storage or `/sdcard/appdata/<app>`, where `<app>` is the permission key
without its extension. A relative storage path is resolved inside that folder
and needs no `storage` permission; `..` cannot leave it. The folder's path is
saved as `"appdata"` in the app's `/config/permissions.json` entry when the
app first uses it, taking the default location from `storage.appdataOnSd` in
`bruce.conf` (internal when no card is mounted), so changing the default
never moves existing apps. A folder on a missing SD card returns
`BRUCE_ERR_INVALID_STATE`. `appdata__read()`/`appdata__write()` read and
atomically replace whole files. App Settings moves a folder between internal
storage and SD (copy, save the new path, delete the old copy), clears it, and
shows its size; both refuse while the app runs. App settings stay in
`/config/<app>.conf` (`app_config`).

Raw IPv4 TCP uses process-owned opaque handles through `tcp__connect()`,
`tcp__listen()`, `tcp__accept()`, `tcp__read()`, `tcp__write()`, and
`tcp__close()`. Connect accepts hostnames, all blocking operations have caller-
supplied timeouts, and EOF is reported as a successful zero-byte read. Handles
are restricted to their owning process and close automatically at process teardown.
The built-in `tcp` terminal app provides client and sequential single-client
listener modes. It forwards raw stdin bytes to the socket and prints received
bytes to stdout; Ctrl+] closes the active mode. The terminal waits for a
launched foreground command to exit, preventing its prompt from competing for
stdin.

SSH client sessions are Core-owned opaque handles backed by the managed
`wolfssl`/`wolfssh` components. They require the independent `ssh` permission, belong
to the creating process, and close automatically at process teardown. The
public API exposes handshake, SHA-256 host-key fingerprint retrieval and
verification, password or ECDSA P-256 key authentication, keypair generation,
PTY shell open/resize, and nonblocking
channel byte I/O with caller-supplied timeouts. Core refuses authentication
until `ssh__verify_host_key_sha256()` succeeds; callers may not silently bypass
host-key verification. Library sessions, channels, and native sockets remain
private to Core and are never exported through the ELF SDK.
The built-in `ssh-keygen` command defaults to an ECDSA P-256 key at
`/.ssh/id_ecdsa`; `--type ed25519` generates an unencrypted OpenSSH Ed25519
private key at `/.ssh/id_ed25519` instead. Both write an OpenSSH-compatible `.pub` file. Host keys
are stored in `/.ssh/known_hosts` (the former `/ssh_known_hosts` is migrated on
first use). The SSH app reads `/.ssh/config` global and matching `Host` sections,
including `HostName`, `User`, `Port`, and `IdentityFile`; command-line values take
precedence. The `ssh --identity <path>` option authenticates with such a private
key after the same mandatory host-key verification flow. Authentication accepts
unencrypted ECDSA P-256 SEC1 PEM and OpenSSH Ed25519 private keys; the default identity
is also selected automatically when it exists unless `--password` is supplied.

Disk Core provides an unrestricted, read-only block-device inventory through
`disk__list()`. It reports the internal flash device, every ESP partition with
its label, offset, size, and parent, and a mounted SD card when present. Storage
Core remains responsible for filesystems and supplies mount-point state to Disk
Core. The built-in `lsblk` command renders this inventory in Linux-style
`NAME MAJ:MIN RM SIZE RO TYPE MOUNTPOINTS` columns. Built-in-only
`disk__mount()` and `disk__unmount()` operations manage the Cardputer SD device
as `sd0` at `/sdcard`; unmount refuses while public SD file handles are open.
Successful SD and internal-partition mounts ensure their backing mount-point
directory exists first, so root directory listings expose mounted filesystems as
ordinary directory entries; a mount failure removes a directory created solely
for that attempt.
The `mount` command lists mounted filesystems when called without arguments,
and `mount sd0 [mount-point]` and `unmount <sd0|/sdcard>` manage the SD card.

Inbound HTTP is a generic Core service exposed through `http_server__*`. A
caller with `http` permission supplies bounded fixed or dynamic route
descriptors. Core copies fixed metadata and bodies, owns the device-wide
ESP-IDF HTTP server, and provides opaque request, receive, header, response, and
chunked-transfer operations without exposing ESP-IDF handles. Dynamic handlers
run concurrently in a bounded worker pool so file transfers do not block quick
requests; callbacks and retained contexts must therefore be thread-safe. The API contains
no Wi-Fi, WebUI, asset, or application policy. The built-in `webui` module
reuses an active Wi-Fi connection or selects a configured station/access point,
serves generated gzip assets from `embedded_resources/web_interface`, and owns
authenticated file management, uploads, command/navigation input, credentials,
screen capture, status, and reboot routes. WebUI sessions and credentials remain
permanently unavailable to external ELF/JS processes. While its HTTP server is
running, WebUI publishes the `module.webui` status icon and removes it after a
successful stop.

`config` is one Core-owned singleton exposed through type-safe field APIs such
as `config__get_bright()`, `config__get_theme_path()`, and
`config__set_sound_enabled(true)`. Scalar getters return values directly;
string, string-array, and credential getters return read-only pointers into the
singleton without allocating or copying. Those pointers remain valid until the
configuration is changed, loaded, or reset and callers must not free them.
`config__get_startup_apps()` returns the singleton's `startupApps` array and
count. Each entry is an AppRunner command line; Main starts all entries in order
and leaves successfully created processes running concurrently.
`config__add_startup_app()` appends a command line only when it is not already
present, and `config__remove_startup_app()` removes one while preserving the
order of the remaining entries. The built-in command exposes these operations as
`config system startup add <name>` and `config system startup remove <name>`,
plus `config system startup up <name>` / `down <name>` to reorder an entry and
a GUI (`config system startup` with no arguments) to add, remove, and reorder
entries interactively; command lines containing spaces must be passed as one
quoted argument. `hotkeys` is a bounded key-to-action object.
`displayBufferedRendering` defaults to true and is applied at boot. When false,
Core does not allocate the full framebuffer; drawing is direct, screenshots are
unavailable, and `config display buffered on|off` changes the setting for the
next boot. The GUI configuration screen exposes the same toggle with its RAM
and behavior tradeoff. `displayDmaFramebuffer` only affects buffered mode and
defaults to true. When false,
the full compositing framebuffer is ordinary internal memory and display
updates are copied through a small DMA-capable row buffer instead of issuing a
full-frame DMA transfer.
Each action is an AppRunner command line: its first token selects a registered
command or loader path and the remaining text is passed as its arguments. The
default `alt + tab` chord runs `process switch next`, cycling foreground focus to
the next background GUI process. The same operation is available through
`process__switch_next()`. The built-in `process` utility supports
`process switch <next|prev|id>`, `process preview`, and `process kill <id|name>`.
`process preview` claims foreground and tiles up to four background GUI processes at a
time through the compositor (`display__set_tiles()`); arrows move the selection
across the grid (paging when more than four qualify), Select foregrounds the
highlighted process, and Back clears the tiles and exits. With overlapping
entries the same call makes windows: each app then draws into a PSRAM buffer of
its own and Core stacks the buffers over the caller's screen at transfer, so
moving or uncovering one needs no redraw. `native_apps/examples/desktop` is a
window manager built on it. Kill names are exact
matches and ambiguous duplicate names fail without killing either process.
The built-in `menu` command launched as `GUI=1 OVERLAY=1 menu` is a transient
top-bar overlay: it preserves the current app's framebuffer beneath the menu.
`OVERLAY=1` is an AppRunner launch assignment for any GUI process that renders
exclusively through display overlays. The menu's `process.next` and
`process.previous` actions cycle relative to the app that opened the menu, not
the temporary menu process.
A hotkey `key` is normally a keyboard chord (`fn`/`ctrl`/`alt`/`shift` joined with
`+`, matched by `modules/input/input_keyboard.c`), but the physical A/B/C/X/SELECT
buttons scanned by `modules/input/input_buttons.c` accept it too, using the
uppercase token names `input_hotkey__name_for_code()` defines: `BTN_A`, `BTN_B`,
`BTN_C`, `BTN_X`, `SELECT`, plus the semantic codes `UP`/`DOWN`/`LEFT`/`RIGHT`/
`BACK`/`MENU`/`HOME`/`DELETE`/`PREV`/`NEXT` and the gamepad-only `BTN_Y`/`BTN_L1`/`BTN_R1`/
`BTN_L2`/`BTN_R2`/`BTN_START`/`BTN_SELECT`/`BTN_THUMB_L`/`BTN_THUMB_R` for future
input sources. On touchscreens `SWIPE_DOWN` is a swipe down from the top edge of the
screen (`modules/input/input_touch.c`); by default it opens the system menu
(`GUI=1 OVERLAY=1 menu`). Prefixing a keyboard chord or button key with `<N>s ` or `<N>ms `
(e.g. `2s space` or `2s BTN_B`) turns it into a hold binding: the action runs
once the key has been held that long; releasing early emits the normal tap and
runs an instant binding for the same key if configured. Only one instant and one hold binding
can usefully target the same key or chord per config; the first configured
instant binding and the first configured hold binding each win. Besides an AppRunner command line, a button
hotkey's action may be
`bind <NAME>`, which rebinds the physical button to a different semantic
code instead of launching anything -- e.g. `"BTN_C": "bind NEXT"` reports a
BTN_C press/release as a `NEXT` press/release instead. Setters
validate and atomically persist immediately. The following
values are permanently protected from ELF and JS, even with `config`:
`wifiAp.ssid`, `wifiAp.pwd`, `webUI.pwd`, `wifiCredentials`, `wifiMAC`, and
`webUI.user`. Built-ins may use those APIs.

Core registers internal LittleFS at runtime over all sector-aligned flash after
the final static partition. The factory partition is 2.5 MiB. It provides
general external-memory
fallback, source staging, and process-lifetime flash-backed ELF code. The flashed partition table remains
usable on 4, 8, 16, and 32 MiB devices while LittleFS consumes the available
remainder reported by the flash driver. Core formats only when the LittleFS
metadata area is erased, so a failed migration mount does not silently erase
nonblank data.

Everything past the final static partition is the *user area*, owned at runtime
by Core's partition manager rather than by `partitions.csv`; the last sector of
flash holds the committed user partition table. The user area always contains
exactly one LittleFS partition labeled `littlefs` at offset 0, mounted at `/`.
That root entry is elastic: it is never given a size, it spans everything below
the lowest extra partition and always keeps at least 64 KiB. A layout holds at
most 8 entries, labels are 1 to 16 characters of `A-Za-z0-9_-`, and sizes round
up to the 4096-byte sector. `swap` is a reserved label carrying the exact
type/subtype core/memory's flash-backed swap allocator looks for, so creating
one is all that is needed to enable swap; any other label is an additional
LittleFS volume that is formatted but not auto-mounted. Because a fresh device
has no `swap` partition, boards without PSRAM start with none until one is
created.

`partition_manager__list_current()` reports the layout this boot is running and
`partition_manager__list_planned()` the layout the next boot will have, tagging
each entry `NEW`, `DELETED`, `FORMAT`, or `UNCHANGED`; `partition_manager__status()`
adds space accounting plus `has_pending_changes` (staged but not committed) and
`reboot_required` (committed but not yet booted into). `stage_create()`,
`stage_delete()`, and `stage_format()` only edit an in-RAM working table,
`commit()` persists it, and `discard()` takes staged edits back. Nothing mounts,
erases, or reformats storage the running system is using: the work a committed
table describes happens once, automatically, early on the next boot. The root
entry can be reformatted but never deleted, and shrinking it reformats it
because LittleFS cannot shrink in place. Mutating calls are restricted to
built-in modules, the same rule `disk__mount()` uses; any app may read the
layout.

The built-in `bparted` app is the front end for that API, in the usual
dual-mode form. Its GUI shows the running layout and the next-boot layout on one
screen over Create, Delete, Format, Apply, and Cancel actions, and warns before
exiting whenever changes are unapplied or applied but not yet booted into. Its
terminal mode offers `list`, `status`, `create`, `delete`, `format`, `apply`,
`cancel`, and `reboot`, where the three mutating verbs stage by default and
`--apply` commits in the same command. Both call the partition manager directly;
neither is layered on the other. When storage is unusable or no external memory
is available, `app_main()` runs `bparted` before autostart so the problem can be
fixed before anything that depends on it starts, and skips the configured
`launcher` startup app for that boot, since it could only fail the same way in a
loop.

`ir` grants access to synchronous ESP-IDF RMT infrared capture and transmit
through `ir__receive()`, `ir__transmit()`, `ir__transmit_raw()`, and
`ir__transmit_code()`. `bruce_ir_code_t` represents a parsed or raw IR-library
record, including raw carrier duty cycle. Captures
are returned as Bruce/Flipper version-1 IR records. Decoded capture recognizes
NEC; NEC, NECext, Samsung32, and Sony SIRC variants can be transmitted. Unknown
captures can be read as raw 38 kHz timings. `ir__transmit_record()` replays an
in-memory capture so learning workflows can test it before saving.
`ir__transmit_file()` replays version-1 `.ir` files and
also requires `storage`, since it uses process-owned public storage handles. One
transmission is always made and `repeats` specifies additional transmissions.
Raw waveform durations may exceed one RMT symbol and are split without changing
the mark/space level; zero-duration transitions are collapsed. A zero carrier
frequency requests an unmodulated waveform.
The hardware is board.c's `ir` device, through `hal_ir.h`; Core has the protocols.

Core shares one RMT receiver among up to six subscriptions. Each blocking
`ir__receive()` call and each process using `ir__listen_start()` gets its own
cursor over the three most recent captures. A completed frame goes only to
subscribers already present. Each chooses its own output format. Slow readers
lose their oldest unread frames independently. The last stop, return or
process exit releases the channel. Local sends pause hardware capture for the
duration of transmission, preserving previously queued frames.

The built-in Infrared app provides regional TV power-code runs, RMT-backed
basic/enhanced/sweep/random/empty jammer patterns, and Learn remote
(`ir_learn.c`). Learn remote keeps the receiver on with `ir__listen_start()`
and lists each button pressed as `ir__listen_take()` hears it: NEC decoded,
else raw, a button pressed again counted on its row. Buttons are named after
their code (Template: Custom), or by a TV, AC, fan, sound or LED-strip
template as they're pressed; each can be tested, renamed or deleted. Save
writes them all to a new version-1 file under `/BruceIR` and hands it to the
`remote` app, as
the RF scanner does: added to a remote, made a new one, kept, or (Cancel)
deleted.
TV-B-Gone uses native compressed waveform records expanded into `IR_CODE_RAW`
`bruce_ir_code_t` values immediately before transmit; it does not depend on the
legacy source at runtime.

`rf` grants access to the NRF24 Core API. `nrf24__probe()` checks physical chip
presence, channel operations cover the hardware range 0 through 125, and
`nrf24__scan()` returns bounded counts from the radio's RPD threshold detector.
RPD results indicate 2.4 GHz activity only; they are not calibrated RSSI and do
not decode packets. Core owns the radio and serializes synchronous operations.
It is board.c's `nrf24` device (`hal_nrf24.h`): CS, CE and an SPI bus it may
share with the SD card or display. Only a radio built into the board is listed there
(T-Embed CC1101 Plus). Boards without one return
`BRUCE_ERR_UNSUPPORTED`. The built-in NRF24 app exposes status and passive spectrum scans in
both launcher GUI and terminal forms. The v1 API intentionally excludes packet
transmit, MouseJack, and constant-carrier jamming.

`rf` also covers the sub-GHz modules (`core_sdk/rf.h`): HAL devices of class
`HAL_CLASS_RF` (`src/hal/drivers/rf/`: SX1262, CC1101) that the board
describes. Any app lists them with `rf__count()`/`rf__info()`; one process at
a time holds a module between `rf__open()` and `rf__close()`, or its exit,
which powers it up and down through `hal_device_get()`/`put()`. A module
measures the signal on a frequency (`rf__rssi()`), or many times at a fixed
interval (`rf__capture()`), which traces a remote's on/off pulses, and
sends pulses back as OOK (`rf__transmit()`, on modules that can: a CC1101
with its GDO0 wired). A listener may transmit too: the listen task and the
transmit take turns on the module's radio lock.

Listening (`rf__listen()`) hands the module to a Core task instead
(`src/core/rf/rf_listen.c`), which runs only while someone listens. It
captures in short windows, letting the SPI bus go between them, and cuts the
readings into bursts (`rf_detect.c`). It decodes each burst with a set of
rtl_433's OOK decoders (`components/rtl_433`), then RCSwitch's twelve
protocols (`rf_rcswitch.c`), and queues it for every listener
(`rf__burst_read()`). Several processes can listen at once, all on the same
frequency. Between bursts the task also measures each listener's sweep
frequencies (`rf__sweep_read()`). Listening keeps going while the app is in the
background.

The built-in `rf` app (`src/modules/rf/`) shows this in tabs: Spectrum
(the frequencies, with each one's signal over time as a waterfall, or as bars),
Signal (the picked capture's pulses), and the captures list. Tall screens get
two tabs, Spectrum and Signal; short ones get three, with Captures on its own.
In the background, the app notifies new captures. It saves a capture to
`/BruceRF` as a `.sub` file (`rf_sub.c`): protocol, bits, key and TE when
RCSwitch decoded it, else `RAW_Data`, then hands the file to `remote`. The SX1262 has no OOK demodulator or
direct receive mode, so the bursts come from its signal-strength readings.

The built-in `remote` app (`src/modules/remote/`) shows a `.sub` (Sub-GHz) or
`.ir` (infrared) file's signals as a remote's buttons, in a list or a grid,
with Options last. A Sub-GHz remote is a `.sub` file holding several signals,
each from its own `Name:` line, with an optional `Icon:`; a plain Flipper or
Bruce `.sub` file is a remote with one button. An infrared remote is a Flipper
or Bruce `.ir` file as it is, each button from its `name:` line, with an
optional `icon:`. Locked, a button sends its signal; unlocked (or a long
press), it can be renamed, given an icon, reordered or deleted. Sub-GHz keys
sent are encoded again with `rf__encode()` (RCSwitch's protocols) and raw ones
sent as they are; an infrared button's record goes to `ir__transmit_record()`.
A remote holds one kind only: "Add from file" offers files of its own kind.
`remote ir` and `remote rf` pick from `/BruceIR` or `/BruceRF` only, for the
Infrared and RF menus' Remotes.
`remote listen <file>` has no screen and is meant for the background
(`BG=1`): `remote_listen.c` listens for the remote's own signals and, for its
buttons named as keys (`input__code_by_name()`: UP, DOWN, LEFT, RIGHT, OK,
BACK, EXIT, MENU, ...), presses those keys with `input__press()`. When Input
Bridge is forwarding over Bluetooth, Select from the remote listener sends
an Enter key to the connected host. Exit and Back send the HID Consumer
Back command used for Android navigation. The device's own Select opens the
Input Bridge menu. Infrared uses
`ir__listen_start()` and `ir__record_matches()`, which compares a capture
with a button: the same frame for a value or a Flipper address/command, or
raw timings within a quarter. Sub-GHz listens with `rf__listen()` on the
first key button's frequency and matches decoded keys; raw .sub buttons are
skipped. A press heard again within 250 ms is the same press. It stops on
`process kill`, or Ctrl+C in the terminal. The remote's Options has "Add to startup as a
BruceOS remote", which saves the remote and adds
`BG=1 remote listen <path>` to the startup apps unless one already listens
to that file; startup commands may be up to
`BRUCE_CONFIG_STARTUP_APP_MAX_LEN` (96) characters. A button's menu (long press, or
unlocked) has "Terminal commands": copies, to the clipboard, the command that
hears its signal or sends it. "Copy listen loop", "Copy listen if (echo)"
and "Copy listen if (emit)" put the line naming the signal into `$sig`
(`sig=$(ir rx | grep "value:")` for NEC and NECext, an address and command
turned into the value `ir rx` prints; `sig=$(rf raw 433.92 | grep " 24 bit
4455CC TE")` for a decoded Sub-GHz key, its TE varying) and test it in an
`if`: in a `while true` loop that echoes the button's name, once with an
else that says "No match", or once running the shell's `emit <KEY>` for a
key picked from the usual ones. Raw buttons, which the receiver can't tell
apart, get only "Copy listen command" (`ir rx raw`, `rf raw <MHz>`). The send line is, for an infrared
button as `ir tx <protocol> <value> <bits>`, `ir tx <protocol> <address>
<command>` or `ir tx_raw <Hz> <timings>` when `ir tx` sends its protocol and
the line fits the shell's 512 characters, else `remote <file> send <button>`.
The scanner's Save opens it to add the signal to a remote.

## Public SDK and migration rules

Maintain two header layers:

- `src/core/` contains private Core implementation headers and ESP-IDF
  details; only Core source may include them.
- `src/core_sdk/` contains the public Core SDK headers used by every built-in
  module and external ELF app.  SDK callers include them with their full,
  unambiguous namespace, for example `"core_sdk/app_runner.h"`.

`core_sdk/ext_mem_loader.h` declares the loader registry
(`app_runner__register_loader()`, `app_runner__run_path()`,
`app_runner__spawn_loader_process()`) that any loader module uses.  Manifest
inspection is provided by the universal `manifest__inspect_path()` in
`core_sdk/manifest.h` / `core/manifest/`; it returns a heap-allocated raw JSON
string that the caller must release with `memory__free()`, auto-detects file format, and replaces
per-loader inspection functions so the launcher, file manager, and any other
tool can inspect any file uniformly.  Built-in ELF and JavaScript
loader modules live under `src/modules/loaders/elf/` and
`src/modules/loaders/js/`, like any other built-in module, not under
`src/core/`.

The component exports the `src/` include root only so those `core_sdk/...`
includes resolve.  Built-in modules include only `core_sdk/...` headers;
their privilege is policy, not access to private C declarations.  The single
exception is the `modules/selftest` diagnostic built-in described under
"Apps and modules own", which may include `src/core/` headers directly; it is
excluded from the SDK-only compile smoke targets in `src/CMakeLists.txt` that
build the other built-ins against the public `core_sdk/` include namespace.  New public
fallible APIs use shared `BRUCE_*` result codes such as `BRUCE_OK`,
`BRUCE_ERR_PERMISSION`, `BRUCE_ERR_NOT_FOUND`, and `BRUCE_ERR_BUSY` by
default, but `bruce_result_t` is not mandatory for every public function.
Use whatever return type is easiest for a caller when the operation cannot
fail or when a simpler type documents the failure case just as clearly, for
example `bool wifi__is_connected(void)`, `char *wifi__get_ssid(void)`
(`NULL` when unavailable), or `int wifi__scan(...)` (network count, or a
negative `BRUCE_*` value on failure).  Document the exact success/failure
values in the header comment above the declaration whenever the type is not
`bruce_result_t`.

### Private headers must not duplicate the public SDK declaration

A Core-private header (`src/core/<module>/<module>_common.h`) must never
redeclare the struct/function signatures that its matching `src/core_sdk/`
header already declares, even if the two currently look identical.  The
implementation `.c` file should `#include "core_sdk/<module>.h"` directly to
pick up the one authoritative declaration of the public contract it
implements, in addition to its own private header for genuinely
Core-internal-only declarations.  Two independent copies of the same public
signature drift the moment either side changes a parameter or return type
(this happened once already with `wifi__scan`/`wifi__is_connected`/
`wifi__get_ssid`/`wifi__get_ip`/`wifi__get_mac` and had to be fixed), and a
mismatched redeclaration is a hard compile error, not a warning.  If a
private header ends up with nothing left to declare, that is expected and
correct — leave it as a documented placeholder rather than re-adding the
public API to give it content.

### API naming and ownership

Public capability functions use exactly `module__action()` names.  For
example, Wi-Fi functions are `wifi__scan()`, `wifi__connect()`, and
`wifi__disconnect()`.  Do not add a `bruce_` function prefix or create a
second SDK wrapper such as `bruce_wifi__scan()`; the public declaration must
refer to the one Core implementation.  `BRUCE_*` is reserved for result codes,
constants, and public type prefixes where appropriate.

When an existing capability is exposed through `src/core_sdk/`, declare its
existing `module__action()` API there.  Do not add a forwarding `.c` file
unless the Core capability itself is genuinely missing.  In particular,
`wifi_common.c` remains the single Wi-Fi implementation; most of its
functions return the public `BRUCE_*` results directly, and the handful that
return `bool`/`int`/`char *` instead are documented in `core_sdk/wifi.h`.
A8 adds permission checks there.


Migrate in vertical slices.  For each capability, first create the Core API,
then route its JavaScript binding, terminal command, and launcher module to
that API.  Do not delete or change BrucePIO_legacy; use it only as the behavioral
reference.  Wi-Fi is the first complete vertical slice.
