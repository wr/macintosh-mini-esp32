# Macintosh Mini ESP32

Firmware that turns an ESP32-P4 board into a tiny 68k Macintosh, for the [Macintosh Mini](https://github.com/wr/macintosh-mini) alarm-clock build. It runs [Basilisk II](https://github.com/kanjitalk755/macemu) (the same emulator and version as the Raspberry Pi build) on the P4, drives the Pi build's 2.8-inch screen directly, and boots Mac OS 8.1 from a memory card.

It's an experiment while the Raspberry Pi Zero 2 W is hard to buy. It works on a bench; it isn't a finished Mini yet.

## What you need

- Waveshare ESP32-P4-NANO (the WIFI6-DB version is what it's tested on)
- Waveshare 2.8inch DPI LCD, the screen the Pi build uses, and the Maclock's dial and buttons, wired as in [docs/wiring.md](docs/wiring.md). The [P4 interposer](hardware/p4-interposer/) is a plug-in board for the same connections, with a boost converter so the clock's battery can run the P4 board; it's designed but not built yet.
- A microSD card formatted FAT32, with these files in its top folder:
  - `ROM`: a 68k Mac ROM (`064DC91D` is a common one), the same file the Pi build uses
  - a disk image ending in `.hda`, `.dsk` or `.img`, for example the Mini's [Mac OS 8.1 disk](https://archive.org/details/macos-8.1-basilisk-ii)
  - optional: `chime.wav`, the startup chime (16-bit WAV at 22 kHz; any of the Pi build's [chimes](https://github.com/wr/macintosh-mini/tree/main/emulators/chimes))
  - optional: `prefs`, Basilisk II settings, one per line (`ramsize 25165824`, `disk /sd/name.hda`)

## Build and flash

Install [ESP-IDF 5.5.6](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32p4/get-started/) or later, then:

```sh
git clone --recursive https://github.com/wr/macintosh-mini-esp32
cd macintosh-mini-esp32
idf.py set-target esp32p4
idf.py -p /dev/cu.usbmodem* flash
```

The build compiles the 68k interpreter from Basilisk II's sources, which takes a few minutes the first time.

## Talking to it over USB

The board's USB-C port carries its log and a small control link. [`tools/mac.py`](tools/mac.py) uses it to take screenshots and click or type on the Mac, so you can work on it without a screen:

```sh
python3 tools/mac.py shot screen.png
python3 tools/mac.py click 20 10
```

## Licence

GPL-2.0-or-later, like Basilisk II. Basilisk II itself is in `third_party/macemu` as a git submodule. The interposer in `hardware/` is CERN-OHL-S-2.0.
