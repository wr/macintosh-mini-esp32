# P4 interposer

A 52 × 63.7 mm, 2-layer KiCad 10 board that joins the Waveshare 2.8" DPI LCD to the Waveshare ESP32-P4-NANO-WIFI6-DB inside the Maclock, in place of the jumper wires in [docs/wiring.md](../../docs/wiring.md). It also carries a 5 V boost converter, so the clock's battery and its floppy-disk power switch run the P4 board the way they run the Pi.

It's the ESP32 counterpart of the Pi build's [GPIO interposer](https://github.com/wr/macintosh-mini/tree/main/maclock-interposer). Designed and checked on paper; not built yet.

## How it fits

- **Screen side:** J3, a 2×20 header, plugs into the screen's 40-pin socket, in the same place as on the Pi interposer. J2, the 1×7 socket for the clock board's `Pi GPIO` cable, is also where the Pi interposer has it, with the same pin order, so the same straight 1×7 Dupont cable connects them.
- **P4 side:** J1 and J4, two 2×13 sockets, plug onto the P4 board's pin headers. The P4 board sits a quarter turn round with its parts facing the screen. Seen from inside the clock, its USB-C port and card slot are on the left, and its Ethernet and USB-A jacks are on the right, where the interposer is cut away so the jacks have room and a keyboard or mouse can plug in.
- The interposer's top edge is 5.7 mm above the top of the screen's board, and the P4 board's top edge is 4.1 mm above it.
- The spacing between the P4 board's two headers (46.5 mm, slightly off the 2.54 mm grid) comes from Waveshare's own layout drawing in its schematic PDF, and was checked against a real board with a 1:1 print.

## Connections

The screen gets both sync lines and 10-bit colour, on the same GPIOs the firmware drives: VSYNC on GPIO 2, HSYNC on GPIO 26, pixel clock 47, data enable 48, backlight 46, red 3–5 on GPIO 27, 32, 33, green 2–5 on GPIO 22–25 and blue 3–5 on GPIO 3–5. The screen's other colour bits are tied to ground. J4 takes the P4 board's left header (P1, seen parts up with USB-C at the top) and J1 its right header (P2).

| J2 pin | Silk | Goes to |
| --- | --- | --- |
| 1 | Dial B | GPIO 21 |
| 2 | GND | Ground |
| 3 | Dial A | GPIO 20 |
| 4 | 5V | The clock's battery after its power switch, about 3.0–4.2 V, into the boost converter |
| 5 | A+ | Not connected: the P4 board drives its own speaker |
| 6 | SW2 | GPIO 36 |
| 7 | SW1 | GPIO 6 |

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
