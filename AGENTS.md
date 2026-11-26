# Macintosh Mini ESP32

Firmware that runs Basilisk II on a Waveshare ESP32-P4-NANO with the Macintosh Mini's 2.8-inch DPI
screen. Sister project of github.com/wr/macintosh-mini (the Raspberry Pi build).

**This file is current state only. Edit it in place; never append dated entries.**

## Rules
- Upstream Basilisk II lives in `third_party/macemu` (git submodule, kanjitalk755/macemu, pinned to
  the same commit as the Pi build's `MACEMU_COMMIT`). Never edit files there. Everything specific to
  the ESP32 goes in `main/`.
- Never commit Apple files: ROMs, disk images, chimes. They live on the memory card.
- Licence: GPL-2.0-or-later, every new file starts with an SPDX line. Hardware in `hardware/` is
  CERN-OHL-S-2.0 instead, with a `LICENSE` in each board's folder, since KiCad files can't carry an
  SPDX line.

## Commands
```sh
. ~/esp/esp-idf-v5.5.6/export.sh        # ESP-IDF 5.5.6 or later; 5.5.1 can't run on P4 rev 3.1
idf.py build
idf.py -p /dev/cu.usbmodem* flash
python3 tools/mac.py shot screen.png    # screenshot over USB (needs pyserial)
python3 tools/mac.py log 20             # 20 seconds of log without resetting the board
```
The serial link runs at 921600 baud. The board's USB-serial bridge resets the P4 when DTR and RTS
change one at a time, so open the port the way `tools/mac.py` does, not with a plain terminal.

## The C5 radio
The board's ESP32-C5 runs Espressif's ESP-Hosted slave firmware; its major.minor version must match
the host's `espressif/esp_hosted` in `main/idf_component.yml` (both 2.12 now). To rebuild and install
it: copy `managed_components/espressif__esp_hosted` somewhere outside the repo, then in its `slave/`
folder run `SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.esp32c5;sdkconfig.ci.sdio"
idf.py set-target esp32c5 build`, and `python3 tools/mac.py radio slave/build/network_adapter.bin`
(about two minutes; the Mac pauses while it runs).

## Layout
```
main/main_esp32.cpp      start-up, Mac RAM and ROM, interrupts, 60 Hz tick, 68k task on core 1
main/video_esp32.cpp     Mac frame buffer -> RGB565, rotated into the portrait panel
main/audio_esp32.cpp     Mac sound and the startup chime
main/sys_esp32.cpp       disk images on the card
main/prefs_esp32.cpp     settings file on the card (Basilisk II prefs format), defaults
main/control.cpp         USB control link: screenshots, mouse, keys
main/board_*.c           the NANO's screen port, card slot, codec, dial and buttons
main/net.c               Wi-Fi through the C5, clock, C5 firmware update
tools/gen_cpu.sh         builds upstream's 68k code generators for the build machine
docs/wiring.md           screen wiring
hardware/p4-interposer/  plug-in board: screen, P4 board, clock cable, 5 V boost (KiCad 10)
```

## How it fits
- Classic UAE 68040 core in memory-banks mode (no direct addressing). Mac RAM, ROM and frame
  buffer are in PSRAM. The 256 KB bank table stays in on-chip RAM; the 256 KB opcode table is moved
  to PSRAM from `sysdeps.h` because both don't fit.
- Core 1 runs only the 68k. Core 0 runs the tick, video, sound and control tasks.
- Screen: 12-bit colour (RGB565 frame buffer, low bits left unwired) so GPIO 6, 20, 21, 36 are free
  for the buttons and dial.
- Sound is 16-bit stereo. The Mac sees 22254.5 Hz; the speaker runs at 22050 Hz because the ES8311
  has no clock setting for 22254.5.
