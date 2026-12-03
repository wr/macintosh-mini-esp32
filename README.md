<h1 align="center">Macintosh Mini ESP32: the Maclock Mac, on an ESP32-P4</h1>

<p align="center">
  <a href="https://github.com/wr/macintosh-mini">Macintosh Mini</a> ⬪
  <a href="#step-2-install-the-software">Install the software</a> ⬪
  <a href="#build-it-yourself">Build it yourself</a> ⬪
  <a href="#donate">Donate</a>
</p>

---

## What is it?

The [Macintosh Mini](https://github.com/wr/macintosh-mini) turns a Maclock, a cheap alarm clock in a miniature Macintosh shell, into a working vintage Mac built around a Raspberry Pi Zero. This is the same Mac on an ESP32-P4 board instead, for when the Raspberry Pi Zero 2 W is hard to buy.

It runs [Basilisk II](https://github.com/kanjitalk755/macemu), the same 68k emulator and version as the Raspberry Pi build, drives the same 2.8-inch screen, and boots Mac OS 8.1 from a memory card. There's no Linux underneath: it starts in seconds, you set it up from your phone, and it updates itself over Wi-Fi.

It's an experiment. It works on a bench; it isn't a finished Mini yet.

## Step 1: Get the parts

**You will need:**
- A Waveshare ESP32-P4-NANO (the WIFI6-DB version is what it's tested on)
- A Waveshare 2.8inch DPI LCD, the screen the Raspberry Pi build uses
- The Maclock's dial and buttons
- A microSD card of 2 GB or more
- A Mac ROM file (`064DC91D` is a common one to search for), the same file the Raspberry Pi build uses

Wire the screen, dial and buttons as in [docs/wiring.md](docs/wiring.md).

The [P4 interposer](hardware/p4-interposer/) is a plug-in board for the same connections. It plugs onto the 10-pin header of the Macintosh Mini's main board, rev 2027.01, which passes on 5 V and the rear USB-C socket's data from the power board and reads the dial and buttons. Both are designed but not built yet.

## Step 2: Install the software

1. Plug the board into your computer and install the firmware from the [install page](https://wr.github.io/macintosh-mini-esp32/) in Chrome or Edge. The first release isn't out yet; until it is, [build it yourself](#build-it-yourself).
2. The Mini's screen shows a QR code for its own Wi-Fi network, "Macintosh Mini XXXX". Join it on your phone and pick your Wi-Fi.
3. Scan the next code on the screen and add your ROM, from a file or a link.
4. Pick a startup chime, your time zone and night dimming. The Mini downloads [our Mac OS 8.1 disk](https://archive.org/details/macos-8.1-basilisk-ii) meanwhile, or takes a disk image of your own, then starts the Mac.

If the card can't be used as it is, the Mini offers to erase it. A card already set up by hand still works: the ROM as `ROM` and a disk image (`.hda`, `.dsk` or `.img`) in its top folder, with an optional `prefs` file of Basilisk II settings.

Once the Mac is running, its settings, its disks and its screen are at `macintosh-mini.local` on your Wi-Fi, or at the name you give the Mini there. To join a different network, hold the left button for 10 seconds.

Updates install themselves at the next start.

* * *

### Build it yourself

_Optional:_ if you want to skip the install page, or change the firmware.

Install [ESP-IDF 5.5.6](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32p4/get-started/) or later, then:

```sh
git clone --recursive https://github.com/wr/macintosh-mini-esp32
cd macintosh-mini-esp32
idf.py set-target esp32p4
idf.py -p /dev/cu.usbmodem* flash
```

The build compiles the 68k interpreter from Basilisk II's sources, which takes a few minutes the first time. It also downloads the same Mac OS 8.1 disk the Mini uses (52 MB, kept in `~/.cache/macintosh-mini-esp32`) to take the setup screen's fonts, Trash icon and Apple logo from it, so the first build needs an internet connection. It also installs [freetype-py](https://pypi.org/project/freetype-py/) into the build folder if your Python doesn't have it.

The board's USB-C port carries its log and a small control link. [`tools/mac.py`](tools/mac.py) uses it to take screenshots and click or type on the Mac, so you can work on it without a screen:

```sh
python3 tools/mac.py shot screen.png
python3 tools/mac.py click 20 10
```

The Mac OS software that comes on the disk, Maclock Status and Maclock Setup, lives in [maclock-software](https://github.com/wr/maclock-software).

## Getting help

Ask in the help forum on [Wells Workshop on Discord](https://discord.gg/gACNgfyB7k), where other builders can help too. Found a bug or want a feature? Open a [GitHub issue](https://github.com/wr/macintosh-mini-esp32/issues).

## Donate

While this project is free and open source, donations are deeply appreciated, and make ongoing development and support possible.
[Donate now](https://www.buymeacoffee.com/wellsworkshop)

## License

Copyright © 2026 Wells Riley.

- **Hardware** (the [interposer](hardware/p4-interposer/) and the [spacer](hardware/p4-spacer/)): [CERN-OHL-S-2.0](./LICENSES/CERN-OHL-S-2.0.txt)
- **Software** (everything else): [GPL-2.0-or-later](./LICENSE), like Basilisk II, which is in `third_party/macemu` as a git submodule

The setup screen's Charcoal and Geneva fonts, its Trash icon and its Apple logo are Apple's, from Mac OS 8.1. They aren't in this repository; the build reads them from the Mac OS 8.1 disk.
