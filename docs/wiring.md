# Wiring

## The screen

The Waveshare 2.8inch DPI LCD has a 40-pin socket laid out like a Raspberry Pi header. On a Pi it runs in 18-bit colour; here it gets 10 bits (3 red, 4 green, 3 blue), and its unused low colour bits are tied to ground. That leaves four of the board's pins free for the dial and buttons and two for the sync signals. The screen needs both syncs: without them it keeps its backlight off.

Screen pins are numbered the Raspberry Pi way (pin 1 is 3.3 V, pin 2 is 5 V). Board pins are on the two 26-pin headers of the ESP32-P4-NANO, seen from the top with the USB-C port up; pin 1 of each header is at the top left.

| Signal | Screen pin | Board header and pin | Board GPIO |
|---|---|---|---|
| 3.3 V | 1 | left 1 | 3V3 |
| 5 V | 2 | left 2 | 5V |
| Ground | 6 | left 6 | GND |
| Ground | 9 | right 3 | GND |
| Pixel clock | 27 | right 15 | 47 |
| Data enable | 28 | right 16 | 48 |
| Backlight | 12 | right 17 | 46 |
| Vertical sync | 3 | right 11 | 2 |
| Horizontal sync | 5 | left 21 | 26 |
| Blue 0 | 7 | left 9 | GND |
| Blue 1 | 29 | left 14 | GND |
| Blue 2 | 31 | right 18 | GND |
| Blue 3 | 26 | right 9 | 3 |
| Blue 4 | 24 | left 12 | 4 |
| Blue 5 | 21 | left 11 | 5 |
| Green 0 | 32 | left 20 | GND |
| Green 1 | 33 | left 25 | GND |
| Green 2 | 8 | left 16 | 22 |
| Green 3 | 10 | left 7 | 23 |
| Green 4 | 36 | left 18 | 24 |
| Green 5 | 11 | left 19 | 25 |
| Red 0 | 38 | right 4 | GND |
| Red 1 | 40 | right 7 | GND |
| Red 2 | 15 | right 25 | GND |
| Red 3 | 16 | left 22 | 27 |
| Red 4 | 18 | left 23 | 32 |
| Red 5 | 22 | left 24 | 33 |

The screen timing comes from Waveshare's own Raspberry Pi overlays: 480 × 640 visible, with their porches and syncs. The overlays ask for a 26.88 MHz pixel clock; the P4 makes 26.67 MHz, about 59.5 frames a second.

## The dial and buttons

They come from J4 on the Macintosh Mini breakout board, the header silkscreened "Pi GPIO" (pin order: Dial B, GND, Dial A, 5V, A+, SW2, SW1). J4's 5V and A+ aren't used here: the board runs from its USB-C port and drives its own speaker.

| Signal | J4 pin | Board header and pin | Board GPIO |
|---|---|---|---|
| Dial A | 3 | left 13 | 20 |
| Dial B | 1 | left 15 | 21 |
| Ground | 2 | right 10 | GND |
| SW1 (right button: shut down) | 7 | right 12 | 6 |
| SW2 (left button: restart) | 6 | left 26 | 36 |

The firmware turns on the board's pull-ups. GPIO 36 is a strapping pin, but holding SW2 at power-on still boots normally (GPIO 35 decides the boot mode). GPIO 6 is also wired to the ESP32-C5 radio's IO2, which on the C5 is only JTAG TMS, so it's free to use.
