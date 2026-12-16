# Wiring

## The screen

The Waveshare 2.8inch DPI LCD has a 40-pin socket laid out like a Raspberry Pi header. On a Pi it runs in 18-bit colour; here it gets 13 bits (4 red, 5 green, 4 blue), and its unused low colour bits are tied to ground. The screen needs both syncs: without them it keeps its backlight off. This is the wiring of the [P4 interposer](../hardware/p4-interposer/) for the main board rev 2027.01, so jumper wires and the board run the same firmware.

Screen pins are numbered the Raspberry Pi way (pin 1 is 3.3 V, pin 2 is 5 V). Board pins are on the two 26-pin headers of the ESP32-P4-NANO, seen from the top with the USB-C port up; pin 1 of each header is at the top left.

| Signal | Screen pin | Board header and pin | Board GPIO |
|---|---|---|---|
| 3.3 V | 1 | left 1 | 3V3 |
| 5 V | 2 | left 2 | 5V |
| Ground | 6 | left 6 | GND |
| Ground | 9 | right 3 | GND |
| Pixel clock | 27 | left 21 | 26 |
| Data enable | 28 | left 26 | 36 |
| Backlight | 12 | right 9 | 3 |
| Vertical sync | 3 | left 7 | 23 |
| Horizontal sync | 5 | left 11 | 5 |
| Blue 0 | 7 | left 9 | GND |
| Blue 1 | 29 | left 14 | GND |
| Blue 2 | 31 | left 22 | 27 |
| Blue 3 | 26 | left 16 | 22 |
| Blue 4 | 24 | left 15 | 21 |
| Blue 5 | 21 | right 16 | 48 |
| Green 0 | 32 | left 20 | GND |
| Green 1 | 33 | left 23 | 32 |
| Green 2 | 8 | left 12 | 4 |
| Green 3 | 10 | right 6 | 0 |
| Green 4 | 36 | left 24 | 33 |
| Green 5 | 11 | right 8 | 1 |
| Red 0 | 38 | right 4 | GND |
| Red 1 | 40 | right 7 | GND |
| Red 2 | 15 | right 11 | 2 |
| Red 3 | 16 | left 13 | 20 |
| Red 4 | 18 | right 15 | 47 |
| Red 5 | 22 | right 17 | 46 |

The screen timing comes from Waveshare's own Raspberry Pi overlays: 480 × 640 visible, with their porches and syncs. The overlays ask for a 26.88 MHz pixel clock; the P4 makes 26.67 MHz, about 59.5 frames a second.

## The link to the main board

The main board rev 2027.01 has a 10-pin `Link` header. GPIO 24 and 25 are the P4's own USB serial port, which the rear USB-C socket reaches through the link; the dial's two contacts and the two buttons come through the link too, each closing to ground, to a TCA9554 input chip on the interposer. The firmware reads that chip (I2C address 0x20) on left 3 (GPIO 7, data) and left 5 (GPIO 8, clock) whenever its INT line on right 12 (GPIO 6, with 10 kΩ up to 3.3 V) goes low. Jumper wires alone leave the dial and buttons unread.

| Signal | Link pin | Board header and pin | Board GPIO |
|---|---|---|---|
| USB D+ | 1 | left 19 | 25 |
| USB D- | 2 | left 18 | 24 |
| Dial B | 3 | TCA9554 P0 | |
| Dial A | 4 | TCA9554 P1 | |
| Ground | 5 | right 10 | GND |
| 5 V | 6 | left 4 | 5V |
| 5 V | 7 | right 1 | 5V |
| Ground | 8 | right 18 | GND |
| Right button (SW1) | 9 | TCA9554 P2 | |
| Left button (SW2) | 10 | TCA9554 P3 | |

While the firmware runs, the P4's own USB port carries the log and takes the same commands as the P4 board's USB-C port (`tools/mac.py`; not yet tried on it). To flash through it, hold BOOT and press RESET first. GPIO 36 (data enable) is a strapping pin, but GPIO 35 decides the boot mode. GPIO 6 is also wired to the ESP32-C5 radio's IO2, which on the C5 is only JTAG TMS, so it's free to use.
