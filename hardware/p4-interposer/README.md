# P4 interposer

A 52 × 63.7 mm, 2-layer KiCad 10 board that joins the Waveshare 2.8" DPI LCD to the Waveshare ESP32-P4-NANO-WIFI6-DB inside the Maclock, in place of the jumper wires in [docs/wiring.md](../../docs/wiring.md). It also carries a 5 V boost converter, so the clock's battery and its floppy-disk power switch run the P4 board the way they run the Pi, and two small chips that read the clock's dial, buttons and battery over the P4 board's I2C bus. That leaves enough of the P4's pins for 15-bit colour.

It needs firmware to match: the pin map below, the dial and buttons through the input chip, and the battery through the fuel gauge.

It's the ESP32 counterpart of the Pi build's [GPIO interposer](https://github.com/wr/macintosh-mini/tree/main/maclock-interposer). Designed and checked on paper; not built yet.

## How it fits

- **Screen side:** J3, a 2×20 header, plugs into the screen's 40-pin socket, in the same place as on the Pi interposer. J2, the 1×7 socket for the clock board's `Pi GPIO` cable, is also where the Pi interposer has it, with the same pin order, so the same straight 1×7 Dupont cable connects them.
- **P4 side:** J1 and J4, two 2×13 sockets, plug onto the P4 board's pin headers. The P4 board sits a quarter turn round with its parts facing the screen. Seen from inside the clock, its USB-C port and card slot are on the left, and its Ethernet and USB-A jacks are on the right, where the interposer is cut away so the jacks have room and a keyboard or mouse can plug in.
- The interposer's top edge is 5.7 mm above the top of the screen's board, and the P4 board's top edge is 4.1 mm above it.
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

| J2 pin | Silk | Goes to |
| --- | --- | --- |
| 1 | Dial B | U2 input P0 |
| 2 | GND | Ground |
| 3 | Dial A | U2 input P1 |
| 4 | 5V | The clock's battery after its power switch, about 3.0–4.2 V, into the boost converter and U3 |
| 5 | A+ | Not connected: the P4 board drives its own speaker |
| 6 | SW2 | U2 input P2 |
| 7 | SW1 | U2 input P3 |

## Dial, buttons and battery

U2, a TI TCA9554, reads the dial and both buttons through its own 100 kΩ pull-ups and pulls GPIO 6 low whenever one of them changes, so the firmware only reads it then. Its inputs take up to 5.5 V, so a cable plugged in one pin off can't damage it. U3, a Maxim MAX17048 fuel gauge, runs from the battery after the clock's power switch and reports its charge in percent as well as its voltage. Both share the P4 board's own I2C bus (GPIO 7 data, GPIO 8 clock) with its audio codec: the codec is at address 0x18, U2 at 0x20 and U3 at 0x36. Waveshare's schematic shows 2.2 kΩ pull-ups on the P4 board, so the interposer adds none.

Pins 20 and 25 of the P4 board's left header, both ground, aren't connected on the interposer: the board's narrowest corner has no room for them. Ten other ground pins join the two boards.

## Power

The clock's battery gives about 3.0–4.2 V, and the P4 board's own 3.3 V regulator needs at least 4.5 V, so on the battery alone the board starts and then resets. U1, a TI TPS61023, boosts the battery to 5.06 V (set by R1 and R2) for the P4 board's 5V pins and the screen, and is sized for 1.5 A.

Q1, Q2, R3 and R4 make a one-way switch (an ideal diode) between the converter and the 5V pins: power can flow from the converter to the P4 board, never back. It matters when the clock is switched on and the P4 board's USB-C port is plugged in as well. The higher of the two supplies then powers the board, the P4 board's own ideal diode keeps the battery's power out of the USB cable, and this switch keeps the USB power out of the battery. Without it, a USB supply above about 5.1 V would flow backwards through the converter into the battery and charge it with no control.

## Bill of materials

| Ref | Qty | Part | LCSC | Side |
| --- | --- | --- | --- | --- |
| J1 | 1 | 2×13 female socket, 2.54 mm, SMD, 8.5 mm — Hong Cheng `HC-PM254-8.5H-2x13PS` | [`C22436160`](https://www.lcsc.com/product-detail/C22436160.html) | P4 |
| J2 | 1 | 1×7 female socket, 2.54 mm, 7.1 mm, through-hole — XFCN `PM254V-11-07-H71-U` | [`C55218706`](https://www.lcsc.com/product-detail/C55218706.html) | Screen |
| J3 | 1 | 2×20 pin header, 2.54 mm, SMD — Hanbo `HB-PH9-254220PB2GOP` | [`C6332245`](https://www.lcsc.com/product-detail/C6332245.html) | Screen |
| J4 | 1 | 2×13 female socket, 2.54 mm, through-hole, 8.5 mm — Hong Cheng `HC-PM254-8.5H-2x13PZ` | [`C22373918`](https://www.lcsc.com/product-detail/C22373918.html) | P4 |
| U1 | 1 | 5 V boost converter, SOT-563 — TI `TPS61023DRLR` | [`C919459`](https://www.lcsc.com/product-detail/C919459.html) | P4 |
| L1 | 1 | 1 µH, 6 A, 6 × 6 mm — TDK `VLS6045EX-1R0N` | [`C404500`](https://www.lcsc.com/product-detail/C404500.html) | P4 |
| C1, C3, C4, C5 | 4 | 22 µF 25 V X5R 0805 — Samsung `CL21A226MAQNNNE` | [`C45783`](https://www.lcsc.com/product-detail/C45783.html) | P4 |
| C2 | 1 | 10 µF 25 V X5R 0805 — Samsung `CL21A106KAYNNNE` | [`C15850`](https://www.lcsc.com/product-detail/C15850.html) | P4 |
| R1 | 1 | 750 kΩ 1% 0402 — UNI-ROYAL `0402WGF7503TCE` | [`C122545`](https://www.lcsc.com/product-detail/C122545.html) | P4 |
| R2 | 1 | 100 kΩ 1% 0402 — UNI-ROYAL `0402WGF1003TCE` | [`C25741`](https://www.lcsc.com/product-detail/C25741.html) | P4 |
| Q1 | 1 | P-channel MOSFET, 30 V 4 A, SOT-23 — AOS `AO3401A` | [`C15127`](https://www.lcsc.com/product-detail/C15127.html) | P4 |
| Q2 | 1 | Dual PNP transistor, SOT-363 — JSCJ `MMDT3906` | [`C20534`](https://www.lcsc.com/product-detail/C20534.html) | P4 |
| R3 | 1 | 10 kΩ 1% 0402 — UNI-ROYAL `0402WGF1002TCE` | [`C25744`](https://www.lcsc.com/product-detail/C25744.html) | P4 |
| R4 | 1 | 51 kΩ 1% 0402 — UNI-ROYAL `0402WGF5102TCE` | [`C25794`](https://www.lcsc.com/product-detail/C25794.html) | P4 |
| U2 | 1 | 8-bit I2C input/output expander, TSSOP-16 — TI `TCA9554PWR` | [`C477924`](https://www.lcsc.com/product-detail/C477924.html) | P4 |
| U3 | 1 | 1-cell fuel gauge, TDFN-8 2 × 2 mm — Maxim `MAX17048G+T10` | [`C2682616`](https://www.lcsc.com/product-detail/C2682616.html) | P4 |
| C6 | 1 | 100 nF 16 V X7R 0402 — Samsung `CL05B104KO5NNNC` | [`C1525`](https://www.lcsc.com/product-detail/C1525.html) | Screen |
| C7 | 1 | 100 nF 16 V X7R 0402 — Samsung `CL05B104KO5NNNC` | [`C1525`](https://www.lcsc.com/product-detail/C1525.html) | P4 |

Both sides carry parts, so order two-sided assembly; J2 and J4 are through-hole. Order blue solder mask and white silkscreen to match the Pi interposer. The schematic carries the same `MPN` and `LCSC` fields, so a BOM exported from it matches this table.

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

Checks before ordering: `kicad-cli pcb drc --refill-zones --schematic-parity --severity-all p4-interposer.kicad_pcb` reports nothing, and ERC on the schematic is clean.

## Licence

CERN-OHL-S-2.0, like the Macintosh Mini's other hardware. See [`LICENSE`](./LICENSE).
