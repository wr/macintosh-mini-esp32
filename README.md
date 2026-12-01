# Macintosh Mini ESP32

Firmware that turns an ESP32-P4 board into a tiny 68k Macintosh, for the [Macintosh Mini](https://github.com/wr/macintosh-mini) alarm-clock build. It runs [Basilisk II](https://github.com/kanjitalk755/macemu) (the same emulator and version as the Raspberry Pi build) on the P4, drives the Pi build's 2.8-inch screen directly, and boots Mac OS 8.1 from a memory card.

It's an experiment while the Raspberry Pi Zero 2 W is hard to buy. It works on a bench; it isn't a finished Mini yet.

## What you need

- Waveshare ESP32-P4-NANO (the WIFI6-DB version is what it's tested on)
- Waveshare 2.8inch DPI LCD, the screen the Pi build uses, and the Maclock's dial and buttons, wired as in [docs/wiring.md](docs/wiring.md). The [P4 interposer](hardware/p4-interposer/) is a plug-in board for the same connections. It plugs onto the 8-pin header of the Macintosh Mini's main board, rev 2027.01, which runs the P4 board from the clock's battery and reads the dial, buttons and battery. Both are designed but not built yet.
- A microSD card of 2 GB or more
- A 68k Mac ROM (`064DC91D` is a common one), the same file the Pi build uses

## Set it up

1. Install the firmware from the [install page](https://wr.github.io/macintosh-mini-esp32/) in Chrome or Edge, with the board plugged into your computer. (Or build it yourself, below.)
2. The Mini's screen shows a QR code for its own Wi-Fi network, "Macintosh Mini XXXX". Join it on your phone and pick your Wi-Fi.
3. Scan the next code on the screen and add the ROM, from a file or a link.
4. Pick a startup chime, your time zone and night dimming. The Mini downloads Mac OS 8.1 from the [Internet Archive](https://archive.org/details/macos-8.1-basilisk-ii) meanwhile, then starts the Mac.

If the card can't be used as it is, the Mini offers to erase it. A card already set up by hand still works: the ROM as `ROM` and a disk image (`.hda`, `.dsk` or `.img`) in its top folder, with an optional `prefs` file of Basilisk II settings.

Settings stay at `macintosh-mini.local` on your Wi-Fi, or at the name you give the Mini there. To join a different network, hold the left button for 10 seconds. Updates install themselves at the next start.

## Build and flash

Install [ESP-IDF 5.5.6](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32p4/get-started/) or later, then:

```sh
git clone --recursive https://github.com/wr/macintosh-mini-esp32
cd macintosh-mini-esp32
idf.py set-target esp32p4
idf.py -p /dev/cu.usbmodem* flash
```

The build compiles the 68k interpreter from Basilisk II's sources, which takes a few minutes the first time. It also downloads the same Mac OS 8.1 disk the Mini uses (52 MB, kept in `~/.cache/macintosh-mini-esp32`) to take the setup screen's fonts and Trash icon from it, so the first build needs an internet connection. It also installs [freetype-py](https://pypi.org/project/freetype-py/) into the build folder if your Python doesn't have it.

## Talking to it over USB

The board's USB-C port carries its log and a small control link. [`tools/mac.py`](tools/mac.py) uses it to take screenshots and click or type on the Mac, so you can work on it without a screen:

```sh
python3 tools/mac.py shot screen.png
python3 tools/mac.py click 20 10
```

## Licence

GPL-2.0-or-later, like Basilisk II. Basilisk II itself is in `third_party/macemu` as a git submodule. The setup screen's Charcoal and Geneva fonts and its Trash icon are Apple's, from Mac OS 8.1; they aren't in this repository and are read from the Mac OS 8.1 disk at build time. The interposer in `hardware/` is CERN-OHL-S-2.0.
