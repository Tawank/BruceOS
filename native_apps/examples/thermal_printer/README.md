# Thermal printer

Drives a serial ESC/POS thermal printer over the unified core UART service
(`core_sdk/uart.h`). Developed against the GOOJPRT / **JP-QR701** 58 mm module
(384 dots per line, TTL serial, 9600 8N1 by default), but it speaks plain
ESC/POS so most 58 mm receipt modules work.

## Setup

The app does **not** ask for pins or baud. It attaches to an existing UART line
that the core already knows about, so you declare the wiring once in the OS and
then just pick the line in the app:

1. Wire the printer: its **RXD** to a free ESP **TX** GPIO, **GND** to a common
   ground, and power the head from an **external 5–9 V** supply (not the ESP).
   TXD back to an ESP RX pin is optional — printing is write-only.
2. In Bruce, go to **Settings > External Modules** and add a **`uart`**
   peripheral, giving it the TX/RX GPIOs and baud (9600 for a stock QR701).
   A board that already exposes a UART header (Grove, Port C, …) shows up too.
3. Open **Thermal printer > Settings > UART line** and pick that line. Set the
   **paper width** (384 dots for 58 mm) while you are there.

The selected line is saved in the app's appdata; its pins and baud belong to
whoever declared it, so this app never reconfigures them.

A line shown as `soft` in the picker is bit-banged over RMT (used only when no
hardware UART controller is free). It works at low rates but is unreliable much
above ~38400 baud, so prefer a hardware line for the printer and keep soft lines
at 9600.

If printing comes out as garbage, the baud rate of the UART line is wrong: hold
the printer's feed button while powering it on to print its self-test page and
read the baud off it (commonly 9600, sometimes 19200 or 115200), then fix it on
the External Modules UART.

## Modes

- **Print text file** — streams a `.txt`/`.log`/`.md`/… file to the printer.
- **Print image** — opens a **preview** first. Any nav key (Up/Down/Left/Right,
  or prev/next) moves between the entries; **OK** opens the focused value for
  adjusting (nav keys change it, OK/Back closes it). The entries are:
  - **Scl** scale, 10–100 % of the paper width,
  - **Aln** align left / centre / right (when narrower than the paper),
  - **Dth** dither: FS (Floyd-Steinberg) / Atk (Atkinson) / Ord (ordered Bayer) / Thr (threshold),
  - **Con** contrast and **Bri** brightness (−8…+8; lower brightness = darker / more ink),
  - **Preview** button — toggles a **1:1 zoom** (one print dot per screen pixel) so
    you can see it up close. The entries stay on screen; nav keys pan a whole screen
    at a time, OK/Back stop panning (the image stays zoomed), and pressing Preview
    again zooms back out.
  - **OK** button prints, **Back** button (or the Back key) cancels.

  The entries pack onto as few lines as the screen width allows.

  The dither/contrast/brightness choices are remembered as defaults. Photos from
  a phone are usually bright, so a straight 1bpp conversion looks washed out —
  the defaults bias a little darker, and dropping **Bri** adds ink.
- **Live keyboard** — keys you type are echoed on screen and sent as you go; the
  printer commits each line on newline. Back exits.
- **Network printer** — a raw TCP **:9100** (JetDirect / "raw") listener that
  forwards whatever a PC sends straight to the printer. Connect to Wi-Fi first,
  then point a host "Generic / Text Only" or raw-9100 queue at the shown IP.
- **Test page** — prints a short sample to check wiring and baud.

## Speed

The QR701 has a small receive buffer and no flow control, and its head prints
slower than 9600 baud delivers bytes. The app therefore paces output — text a
line at a time, images a band at a time — waiting for each piece to leave the
UART and for the head to catch up before sending the next. Large jobs are
deliberately not instant; this is what stops the tail of a job being dropped.

## Building

```bash
python3 native_apps/tools/build_apps.py --target elf --idf-target esp32s3 --app thermal_printer
```

Output: `native_apps/examples/thermal_printer_esp32s3.elf`.
