# Wiring the screen

The Waveshare 2.8inch DPI LCD has a 40-pin socket laid out like a Raspberry Pi header. On a Pi it runs in 18-bit colour; here it runs in 16-bit (RGB565), so the lowest blue and red bits are tied to ground. It needs no sync wires: the P4 sends a data-enable signal instead.

Screen pins are numbered the Raspberry Pi way (pin 1 is 3.3 V, pin 2 is 5 V). Board pins are the two 26-pin headers on the ESP32-P4-NANO, seen from the top with the USB-C port up; pin 1 of each header is at the top left.

| Signal | Screen pin | Board header and pin | Board GPIO |
|---|---|---|---|
| 3.3 V | 1 | left 1 | 3V3 |
| 5 V | 2 | left 2 | 5V |
| Ground | 6 | left 6 | GND |
| Ground | 9 | right 3 | GND |
| Pixel clock | 27 | right 15 | 47 |
| Data enable | 28 | right 16 | 48 |
| Backlight | 12 | right 17 | 46 |
| Blue 0 | 7 | left 9 | GND |
| Blue 1 | 29 | right 12 | 6 |
| Blue 2 | 31 | right 11 | 2 |
| Blue 3 | 26 | right 9 | 3 |
| Blue 4 | 24 | left 12 | 4 |
| Blue 5 | 21 | left 11 | 5 |
| Green 0 | 32 | left 13 | 20 |
| Green 1 | 33 | left 15 | 21 |
| Green 2 | 8 | left 16 | 22 |
| Green 3 | 10 | left 7 | 23 |
| Green 4 | 36 | left 18 | 24 |
| Green 5 | 11 | left 19 | 25 |
| Red 0 | 38 | left 14 | GND |
| Red 1 | 40 | left 26 | 36 |
| Red 2 | 15 | left 21 | 26 |
| Red 3 | 16 | left 22 | 27 |
| Red 4 | 18 | left 23 | 32 |
| Red 5 | 22 | left 24 | 33 |

GPIO 6 is also wired to the board's ESP32-C5 radio, so the firmware holds the radio in reset while the screen uses that pin. Wi-Fi is off for now.

The screen timing comes from Waveshare's own Raspberry Pi overlays: a 26.88 MHz pixel clock, 480 × 640 visible, about 60 frames a second.
