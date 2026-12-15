# Desktop

A desktop in the style of KDE, as a native ELF app with an LVGL screen: running
apps in windows, a taskbar, and a start menu with the launcher's entries.

```bash
python3 native_apps/tools/build_apps.py --target elf --idf-target esp32s3 --app desktop
```

Copy `native_apps/examples/desktop_esp32s3.elf` to `/apps` on the device. It
needs firmware from the same source tree: older ones lack the functions it calls.

## Using it

- The button at the bottom left opens the start menu; its last row leaves the
  desktop. Apps of the launcher's main menu are also icons on the desktop.
- A window's buttons minimise, maximise and close it. Close asks the app to
  end, and ends it by force if it is still running 0.3 s later.
- Drag the title bar to move a window, its bottom right corner to resize it.
  Tap the title bar twice to maximise, or drag a maximised window to free it.
- The taskbar has a button for every app, with its icon (from its manifest, or
  the launcher's menu for built-in ones) and, if there is room, its name. It
  shows the window, or minimises the one in front; minimised apps go on running.
  Hold it for a menu: minimise, maximise, close.
- The right side of the taskbar has the status icons, the battery and the clock.
- Keys go to the window in front. Hold Back to move through the taskbar with
  the keys instead; Back returns to the window. Select on an app's button shows
  it, held for a second it opens that app's menu.
- Switching to another app (e.g. `alt + tab`) shows that app full screen; the
  windows are back once the desktop is in front again.

Up to 8 windows show at once. On a small screen new windows start maximised.

## How it works

It uses the calls the process preview uses: `display__set_tiles()` to show the
apps and `input__forward()` to pass them the input. Each window's app draws into
memory of its own (PSRAM, 2 bytes per pixel), so it needs buffered rendering
(on by default; `config display buffered on` in the
terminal, then a restart, turns it back on).

`desktop.c` has the main loop and the input, `windows.c` the windows, `panel.c`
the taskbar, `tray.c` its status icons and battery, `menu.c` the start menu,
the windows' menus and the desktop's icons, and `apps.c` finds
the names and icons of running apps.
