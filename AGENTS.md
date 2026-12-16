# Macintosh Mini ESP32

Firmware that runs Basilisk II on a Waveshare ESP32-P4-NANO with the Macintosh Mini's 2.8-inch DPI
screen. Sister project of github.com/wr/macintosh-mini (the Raspberry Pi build).

**This file is current state only. Edit it in place; never append dated entries.**

## Rules
- Upstream Basilisk II lives in `third_party/macemu` (git submodule, kanjitalk755/macemu, pinned to
  the same commit as the Pi build's `MACEMU_COMMIT`). Never edit files there. Everything specific to
  the ESP32 goes in `main/`.
- Never commit Apple files: ROMs, disk images, chimes. They live on the memory card.
- The setup screen's Charcoal, Geneva, Trash and Apple logo are Apple's: `tools/gen_setup_os8.py` takes them from the
  Mac OS 8.1 disk at build time (into `build/setup_os8/`). Never commit them or anything made from them.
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
tests/run.sh                            # the tests, on this computer (no board, no ESP-IDF)
tests/check.sh                          # quick checks: scripts parse, SPDX lines, version.txt
```
The log and the control link are on two ports: the P4 board's own USB-C port (a USB-serial bridge on
UART0), and the P4's built-in USB serial port (GPIO 24, 25), which is the rear socket on rev 2027.01.
`tools/mac.py --port` picks one; a reply goes to the port that asked. The built-in port hasn't been
tried yet. The bridge runs at 921600 baud. The board's USB-serial bridge resets the P4 when DTR and RTS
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
main/audio_esp32.cpp     Mac sound, the startup chime, and setup's two notes for Wi-Fi joined or not
main/sys_esp32.cpp       disk images on the card
main/disks.c             the Mac's disks: every disk image on the card, which are mounted, the
                         startup disk, a disk coming in (upload, link or Mac OS 8.1), checked
                         before it's written
main/disks_web.c         the Disks window's requests (/disks...): list, add, mount, copy out, remove
main/web_disks.js        the Disks window on the settings page, and adding a disk during setup
main/mac_pause.h         holding the Mac still while its disks are copied or changed
main/prefs_esp32.cpp     settings file on the card (Basilisk II prefs format), defaults
main/timer_esp32.cpp     the Mac's clocks, and the 68k's rest while Mac OS is idle (mac_busy.h)
main/control.cpp         USB control link: screenshots, mouse, keys
main/board_*.c           the NANO's screen port, card slot, codec, I2C bus, dial and buttons
main/controls_logic.c    what the dial's and buttons' levels mean: brightness steps, presses, holds
main/net.c               Wi-Fi through the C5, setup hotspot, clock, C5 firmware update
main/setup.c             setup before the Mac starts: card, Wi-Fi, ROM, a disk (Mac OS 8.1 or one
                         of the owner's), settings
main/setup_web.c         the phone pages, System Stats' numbers (/about.json), the pages' icon, and the
                         hotspot's name server
main/web_auth.c          the pages' password: off unless the owner sets one; the sign-in cookie
main/web_style.css       the pages' Platinum look, setup and settings alike
main/web_settings.js     the Settings window: saving in place, with a toast for how it went
main/web_screen.c        the Mac's screen on the settings page (a WebSocket), the mouse and keys back,
                         and the case's activity light
main/web_screen.js/.css  the settings page once the Mac runs: the screen in its case, its buttons,
                         System Stats
main/favicon.png         the pages' icon, a compact Mac drawn for this project
main/setup_screen.c      the setup window on the Mini's screen, drawn as a Mac OS 8.1 program at twice
                         the Mac's size (320x240, each pixel doubled)
main/setup_icons.h       generated by tools/gen_setup_icons.py: the setup screen's own icons
main/settings.c          the Mini's name, chime, time zone, night dimming (NVS)
main/downloads.c         Mac OS 8.1 from the Internet Archive (unzipped as it downloads), ROM checks
main/update.c            updates from GitHub releases, installed at the next start, with rollback
main/usb_input.c         USB mouse and keyboard on the USB-A port (boot protocol -> ADB)
main/ether_esp32.cpp     the Mac's network: AppleTalk over Basilisk II's UDP tunnel, the rest
                         through Basilisk II's slirp (built from the submodule, main/slirp_port/)
main/serial_esp32.cpp    the Mac's modem port: answers the Mac OS software's requests (MiniLink.h)
main/mac_link.c          status and settings kept ready for those requests; saves changes from Mac OS;
                         Restart, which asks Mac OS first
main/tz_zones.h          generated by tools/gen_tz.py from the tz database
web/                     the install page (GitHub Pages, ESP Web Tools)
.github/workflows/       release.yml: a vX.Y.Z tag builds, publishes the release and the install page
                         ci.yml: pull requests and main run the tests, the spacer's tests and a build
tests/                   tests of the firmware's own logic, run on the build machine: test_*.c
                         compile files from main/ as they are against stand-ins for the board
                         (stubs/: the card is a folder, NVS is in memory); images.h makes the disk
                         images, ROMs and zips they use, so no Apple file is needed
tools/gen_cpu.sh         builds upstream's 68k code generators for the build machine
tools/gen_setup_os8.py   the setup screen's fonts, Trash and Apple logo, from the Mac OS 8.1 disk (build time)
docs/wiring.md           screen wiring
hardware/p4-interposer/  plug-in board: screen, P4 board, link to the main board rev 2027.01 (KiCad 10)
hardware/p4-spacer/      printed post that stops the interposer tipping toward the screen (build123d;
                         build.sh runs the tests and writes the STL and STEP)
```

## Tests
- `tests/run.sh` builds each `tests/test_*.c` with `main/disks.c`, `main/downloads.c` and
  `main/controls_logic.c` and runs it
  with the compiler's address and undefined-behaviour checkers on. Covered: a disk coming in (raw,
  DiskCopy 4.2, zip, the browser's compression, every refusal), the disk list and startup disk,
  mounting, deleting at the next start, checking a ROM, and the dial and buttons (turns, bounce,
  presses and holds; not the chip itself). Nothing else has tests yet.
- To test another file from `main/`, add it to the compile line in `run.sh` and give `tests/stubs/`
  whatever ESP-IDF header it needs. A test that changes how the firmware's code is written is the
  wrong way round: the one exception is `BOARD_CARD_DIR`, which the tests set to a folder.
- The P4's ROM unzips with miniz; the tests download miniz's release (pinned and checked in
  `run.sh`) into `build/tests/` for the same code.

## Releases
- `version.txt` is the version; a release is a tag `v` + that version, pushed by a maintainer.
  Minis on Wi-Fi install it at their next start. Updates and the install page need the repo
  public: GitHub serves neither release downloads nor Pages for a private repo here.
- `downloads.h` pins the Mac OS 8.1 disk; keep it in step with `DISK_DL_*` in the Pi build's
  `setup.sh`. The disk's recipe is in github.com/wr/maclock-software (`disk-image/`).

## How it fits
- Classic UAE 68040 core in memory-banks mode (no direct addressing). Mac RAM, ROM and frame
  buffer are in PSRAM. The 256 KB bank table stays in on-chip RAM; the 256 KB opcode table is moved
  to PSRAM from `sysdeps.h` because both don't fit.
- Core 1 runs only the 68k. Core 0 runs the tick, video, sound and control tasks.
- When Mac OS is idle (upstream's SynchIdleTime patch, pref `idlewait`) the 68k sleeps until the
  Mac's next interrupt. Anything that should wake the Mac sets its interrupt flag before calling
  `TriggerInterrupt()`. `mac_busy_percent()` is the share of the last few seconds it was awake.
- Screen: the panel's DMA reads the PSRAM frame buffer directly. Bounce buffers drifted for good
  when a refill was missed during a flash write, and cost CPU.
- Screen: when PSRAM can't keep up, the panel runs dry (an underrun) and the picture rolls for good.
  ESP-IDF only restarts the scan for this on the S3, so `board_lcd.c` checks for an underrun at
  each frame end and restarts the panel in that vertical blank.
- Screen: 13-bit colour (RGB565 frame buffer, low bits left unwired), the pin map of the P4
  interposer for the main board rev 2027.01 (`docs/wiring.md`). GPIO 24, 25 stay free: they are the
  P4's own USB serial port, which the rear USB-C socket reaches. The panel needs both syncs: without
  them it keeps its backlight off.
- Screen: `pclk_active_neg` is 0. With 1 the panel reads the colour lines as they change, which
  shows as pink greys and noise in one-pixel patterns. The control link's `lines`, `ramp` and `bars`
  commands draw test pictures for this and for a wrong colour wire.
- Dial and buttons: on rev 2027.01 the main board passes them through the link to a TCA9554 on the
  P4 interposer (an input chip, I2C 0x20, on the bus the codec uses: `board_i2c.c`; P0 dial B, P1
  dial A, P2 SW1, P3 SW2). The chip pulls INT (GPIO 6) low when one changes and lets go when it's
  read, so `board_controls.c` reads it then, and every 100 ms in case. What the levels mean (dial
  steps, debounce, the 10-second hold) is in `controls_logic.c`, which has no hardware in it.
  Without the chip (a P4 board without the interposer) they do nothing and it's looked for every
  2 s. Asleep, the dial and left button are made outputs so only the right button wakes the board.
  Not yet tried on rev 2027.01 boards: none exist yet.
- No board tells the P4 its battery's level, so the 'MS' reply has no battery flags and Mac OS shows
  no battery, as on the Pi.
- The Mac OS software (Maclock Status and Maclock Setup) lives in github.com/wr/maclock-software,
  with `MiniLink.h`, the requests and replies it uses, and its releases carry `Maclock.sit`. It
  writes requests to the modem port and reads the replies; the
  Pi build answers the same requests from a program on its emulator's modem port. Replies come from
  a copy a core-0 task keeps fresh, so the 68k never waits on Wi-Fi or flash. Mac OS software
  already out there keeps sending its requests: never change or drop one, only add.
- Restart (settings page, left button) asks Mac OS first when Maclock Status says it can: the
  'MS' reply's restart flag tells it, and it has the Finder send itself its Restart event, so each
  application quits and can ask to save. The event only works sent from the Finder while it's in
  front; from another application the Finder's restart stalls after the first save prompt. At the
  Mac's reset that follows (`ether_reset`) the Mini restarts itself. Without Maclock Status, with
  no answer in 10 s, or pressed again while Mac OS restarts, Restart restarts at once.
- Every disk image on the card is one of the Mac's disks unless the owner unmounts it in the Disks
  window (as on the Pi build): NVS keeps the names of the unmounted ones, so a disk put on the card
  by hand or added in the window starts out mounted. Basilisk II takes its disks when it starts, so
  a disk added, mounted or unmounted waits for a restart; `disks.c` remembers what the Mac was given
  at this start, and the window tags what differs "Restart required". A disk the Mac wasn't given
  is deleted at once, and copied out without pausing the Mac.
- Deleting a disk the Mac was given only marks it, because Mac OS has the disk open: a file of
  the same name in the card's `.delete` folder, holding the disk's size. Marked disks are deleted
  at the next start, before the web pages and Basilisk II start; a disk whose size no longer
  matches its mark stays. While one is marked, Special > Restart in Mac OS restarts the Mini too.
- The web pages can ask for a password ("Web page password" in Settings and in Maclock Setup, off
  by default; set at `/password`, apart from Save). NVS holds a salted hash and a
  random key; a browser that signs in gets the key as its cookie, so setting the password again
  signs every browser out. Every handler but sign-in and the icon starts with `web_auth_gate`; a
  new one must too. The hotspot's pages (join Wi-Fi, erase a card) stay open. A forgotten password
  is turned off by the left button's 10 seconds (with Wi-Fi setup) or in Maclock Setup, which can
  turn it off but never set one. The pages are plain HTTP, so this keeps other people on the Wi-Fi
  out; it hides nothing from someone listening to the network.
- The radio answers one request at a time, and ESP-Hosted gives up on an answer after 5 seconds but
  still takes it when it comes: the next request then gets it, and every answer after is one behind
  (a scan lists nothing, the radio's version reads as nonsense). A scan takes about 12 seconds, so
  nothing else may ask the radio while one runs: `net.c` waits for the station to start before the
  radio counts as ready, and `scanning` keeps the signal requests away.
- Sound is 16-bit stereo. The Mac sees 22254.5 Hz; the speaker runs at 22050 Hz because the ES8311
  has no clock setting for 22254.5.
