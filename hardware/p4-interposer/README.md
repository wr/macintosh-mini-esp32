# P4 interposer

A 52.1 × 58.6 mm, 2-layer KiCad 10 board that joins the Waveshare 2.8" DPI LCD to the Waveshare ESP32-P4-NANO-WIFI6-DB inside the Maclock, in place of the jumper wires in [docs/wiring.md](../../docs/wiring.md), and links both to the Macintosh Mini's [main board](https://github.com/wr/macintosh-mini/tree/main/maclock-pcb), rev 2027.01, the board behind the screen that the Pi build uses too. It's plain wiring plus one resistor: the main board makes the 5 V supply from the clock's battery and carries the chips that read the dial, the buttons and the battery, so the P4 board reaches them over its own I2C bus. That leaves enough of the P4's pins for 15-bit colour.

It needs firmware to match: see [What the firmware needs](#what-the-firmware-needs).

It's the ESP32 counterpart of the Pi build's [GPIO interposer](https://github.com/wr/macintosh-mini/tree/main/maclock-interposer). Designed and checked on paper; not built yet, and neither is the main board it plugs into.

## How it fits

- **Screen side:** J3, a 2×20 header, plugs into the screen's 40-pin socket, in the same place as on the Pi interposer. J2, a 1×8 socket, plugs straight onto the main board's 8-pin `Link` header, and sits where the Pi interposer's socket does. The 2027.01 header counts its pins the other way round from the 2026.11 one, so J2 is turned round to match: seen from the screen side, pin 1 (`SDA`) is on the right. Every pin is labelled, on both sides. The pin numbers match the main board's, so a straight 8-way cable, pin 1 to pin 1, also works.
- **Heights:** the screen's socket is only 3.9 mm tall, so J3 has 3 mm pins: they go all the way in and the screen's board sits 6.44 mm in front of the interposer, with the socket resting on J3's plastic. A header with the usual 6 mm pins bottoms out on the screen's board instead, with about 2 mm of bare pin showing. That brings the interposer close to the main board, so J2 is a short socket, 3.55 mm tall: the main board's link header has 4 mm pins, and about 1.6 mm of them shows between the two.
- **Spacer:** J1 and J4 hold the P4 board firmly, but the interposer's top half is held off the screen only by J3 at the bottom. A printed post, stuck on the screen side with foam tape, rests on the back of the screen and stops the stack tipping toward it. See [`../p4-spacer/`](../p4-spacer/).
- **P4 side:** J1 and J4, two 2×13 sockets, plug onto the P4 board's pin headers. J1 is surface-mount and stands 8.9 mm off the board on its leads; J4 is through-hole and stands 8.5 mm. So the P4 board sits 0.4 mm further out at J1, about half a degree over the 46.5 mm between them. J1 has to be surface-mount because J3's pads reach into where its holes would go, and J4 can't be, because its leads would overhang the board's edge. The P4 board sits a quarter turn round with its parts facing the screen. Seen from inside the clock, its USB-C port and card slot are on the left, and its Ethernet and USB-A jacks are on the right, where the interposer is cut away so the jacks have room and a keyboard or mouse can plug in.
- **Speaker:** plug the clock's speaker into the P4 board's own speaker header, not the main board's `Spkr` socket, which stays empty. The P4 board drives the speaker itself, so a speaker plugged into the main board gives a silent Mini. It isn't checked yet whether the speaker's 1.25 mm PicoBlade plug fits the P4 board's header.
- The interposer's top edge is 0.8 mm above the top of the screen's board, and the P4 board's top edge is 0.8 mm below it, so the stack clears the handle in the clock's rear shell (checked with a printed block in a real shell).
- The spacing between the P4 board's two headers (46.5 mm, slightly off the 2.54 mm grid) comes from Waveshare's own layout drawing in its schematic PDF, and was checked against a real board with a 1:1 print.

## Connections

The screen gets 15-bit colour (bits 1–5 of red, green and blue: 32,768 colours, the same as the Mac's Thousands mode) and both sync lines. Its lowest bit of each colour is tied to ground. That uses every spare pin on the P4 board's headers: GPIO 54 resets the radio chip, GPIO 53 switches the speaker on, and GPIO 37 and 38 carry the USB console. Each signal is on the P4 pin that routes best: the pins of the P4 board's lower header take the screen pins right opposite them, and the upper header's pins follow the screen pins' left-to-right order, so no lines cross. J4 takes the P4 board's left header (P1, seen parts up with USB-C at the top) and J1 its right header (P2).

| Signal | Screen pin | P4 pin | GPIO |
| --- | --- | --- | --- |
| Pixel clock | 27 | P1-18 | 24 |
| Data enable | 28 | P1-19 | 25 |
| Horizontal sync | 5 | P1-11 | 5 |
| Vertical sync | 3 | P1-7 | 23 |
| Backlight | 12 | P2-9 | 3 |
| Red 1 | 40 | P1-26 | 36 |
| Red 2 | 15 | P2-11 | 2 |
| Red 3 | 16 | P1-13 | 20 |
| Red 4 | 18 | P2-15 | 47 |
| Red 5 | 22 | P2-17 | 46 |
| Green 1 | 33 | P1-23 | 32 |
| Green 2 | 8 | P1-12 | 4 |
| Green 3 | 10 | P2-6 | 0 |
| Green 4 | 36 | P1-24 | 33 |
| Green 5 | 11 | P2-8 | 1 |
| Blue 1 | 29 | P1-21 | 26 |
| Blue 2 | 31 | P1-22 | 27 |
| Blue 3 | 26 | P1-16 | 22 |
| Blue 4 | 24 | P1-15 | 21 |
| Blue 5 | 21 | P2-16 | 48 |
| Red 0, green 0, blue 0 | 38, 32, 7 | Ground | |

J2, the link to the main board:

| J2 pin | Silk | Goes to |
| --- | --- | --- |
| 1 | SDA | I2C data: P1-3, GPIO 7 |
| 2 | SCL | I2C clock: P1-5, GPIO 8 |
| 3 | GND | Ground |
| 4 | 5V | The P4 board's 5V pins (P1-2, P1-4, P2-1) and the screen's |
| 5 | 5V | Same as pin 4 |
| 6 | GND | Ground |
| 7 | INT | P2-12, GPIO 6, with R1 (10 kΩ) up to 3.3 V |
| 8 | AUD | Not connected: the P4 board drives its own speaker |

Pins 20 and 25 of the P4 board's left header, both ground, aren't connected on the interposer: the board's narrowest corner has no room for them. Ten other ground pins join the two boards.

## Dial, buttons and battery

Both chips are on the main board now, at the same I2C addresses as before. Its TCA9554 input chip (0x20) reads the dial and both buttons and pulls INT low whenever one of them changes, so the firmware only reads it then. Its MAX17048 fuel gauge (0x36) reports the battery's charge in percent as well as its voltage. They share the P4 board's own I2C bus (GPIO 7 data, GPIO 8 clock) with its audio codec at 0x18. Both chips run from the battery ahead of the clock's power switch, so they answer whenever a battery is connected, with the clock switched on or off. With no battery at all, and the P4 board running from USB-C alone, neither of them answers.

The main board has no pull-ups on SDA, SCL or INT. Waveshare's schematic shows 2.2 kΩ pull-ups for SDA and SCL on the P4 board, so the interposer adds none there. INT is an open-drain output, so R1 on the interposer pulls it up to the P4 board's 3.3 V.

## Power

The main board boosts the clock's battery (about 3.0–4.2 V) to 5.06 V and sends it out through a one-way switch on the link's two 5V pins. The interposer passes them straight to the P4 board's 5V pins and the screen. The P4 board's own regulator needs at least 4.5 V, which is why the battery can't feed it directly.

When the clock is switched on and the P4 board's USB-C port is plugged in as well, the higher of the two supplies powers the board. The P4 board's own ideal diode keeps the battery's power out of the USB cable, and the main board's one-way switch keeps the USB power out of the battery, so the interposer needs no switch of its own.

The link's AUDIO pin is left unconnected. P4 builds play sound through the P4 board's own speaker amplifier, and a 100 kΩ resistor on the main board holds that pin low.

## What the firmware needs

- The screen's pin map in the table above.
- The dial and buttons through the main board's TCA9554 at 0x20 on GPIO 7 (SDA) and GPIO 8 (SCL): P0 is dial B, P1 dial A, P2 SW2 and P3 SW1. Its INT line on GPIO 6 goes low on any change, a dial step or a button press or release, and stays low until the firmware reads the chip. GPIO 6 can wake the P4 from sleep, as SW1 does today.
- Missing chips. With no battery connected and the P4 board running from USB-C alone, nothing answers at 0x20 or 0x36, so the dial, the buttons and the battery reading don't work. The firmware should cope with that, but expect it only when there's no battery: with a battery connected, both chips answer whether the clock is switched on or off.
- The battery through the main board's MAX17048 at 0x36. The main board's [README](https://github.com/wr/macintosh-mini/tree/main/maclock-pcb#design-notes) has two rules for it: never set `MODE.EnSleep`, and write `VRESET` down to 2.5 V at start-up.
- Nothing on the speaker side: sound stays on the P4 board's own amplifier.

## Bill of materials

| Ref | Qty | Part | LCSC | Side |
| --- | --- | --- | --- | --- |
| J1 | 1 | 2×13 female socket, 2.54 mm, SMD, 8.5 mm — Hong Cheng `HC-PM254-8.5H-2x13PS` | [`C22436160`](https://www.lcsc.com/product-detail/C22436160.html) | P4 |
| J2 | 1 | 1×8 female socket, 2.54 mm, 3.55 mm, through-hole — XFCN `PM254V-11-08-H355-U` | [`C55595096`](https://www.lcsc.com/product-detail/C55595096.html) | Screen |
| J3 | 1 | 2×20 pin header, 2.54 mm, SMD, 3 mm pins, two locating pegs — Liansheng `PH-00695` | [`C2685180`](https://www.lcsc.com/product-detail/C2685180.html) | Screen |
| J4 | 1 | 2×13 female socket, 2.54 mm, through-hole, 8.5 mm — Hong Cheng `HC-PM254-8.5H-2x13PZ` | [`C22373918`](https://www.lcsc.com/product-detail/C22373918.html) | P4 |
| R1 | 1 | 10 kΩ 1% 0402 — UNI-ROYAL `0402WGF1002TCE` | [`C25744`](https://www.lcsc.com/product-detail/C25744.html) | P4 |

Both sides carry parts, so order two-sided assembly; J2 and J4 are through-hole. J3's footprint, in `p4-interposer.pretty`, follows Liansheng's drawing: its pads are a little longer than KiCad's standard ones, and it has two holes for the header's locating pegs. Order red solder mask and white silkscreen, like the other rev 2027.01 boards. The screen side carries one white label, THIS SIDE FACING SCREEN, with the lettering cut out of it; J2's pin names, the open-hardware logo and the character are plain white, as on the Pi interposer. The branding is on the P4 side. The schematic carries the same `MPN` and `LCSC` fields, so a BOM exported from it matches this table.

Two more items aren't part of the board order. The owner supplies and fits them: the printed post from [`../p4-spacer/`](../p4-spacer/), and a piece of double-sided foam mounting tape about 1 mm thick, enough to cover the post's 8 mm end.

## Fabrication files

Generated with `kicad-cli` into `production/`, which git ignores:

```sh
K=/Applications/KiCad/KiCad.app/Contents/MacOS/kicad-cli
mkdir -p production/gerbers
$K pcb export gerbers -l "F.Cu,B.Cu,F.Paste,B.Paste,F.Silkscreen,B.Silkscreen,F.Mask,B.Mask,Edge.Cuts" -o production/gerbers/ p4-interposer.kicad_pcb
$K pcb export drill --format excellon --excellon-separate-th -o production/gerbers/ p4-interposer.kicad_pcb
(cd production && zip -qj p4-interposer-gerbers.zip gerbers/* && rm -r gerbers)
$K pcb export pos --format csv --units mm --side both -o production/p4-interposer-positions.csv p4-interposer.kicad_pcb
$K sch export bom --fields 'Reference,${QUANTITY},Value,Footprint,MPN,LCSC' --group-by 'Value,Footprint,MPN' -o production/p4-interposer-bom.csv p4-interposer.kicad_sch
```

Checks before ordering: `kicad-cli pcb drc --refill-zones --schematic-parity --severity-all p4-interposer.kicad_pcb` reports no errors and nothing unconnected, and ERC on the schematic is clean. DRC's only warning is expected: the "Macintosh Mini" lettering has thinner strokes than the board's minimum for silkscreen text, as on the Pi interposer.

## Licence

CERN-OHL-S-2.0, like the Macintosh Mini's other hardware. See [`LICENSE`](./LICENSE).
