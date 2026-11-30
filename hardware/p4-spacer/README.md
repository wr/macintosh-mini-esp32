# P4 spacer

A small 3D-printed post that keeps the [P4 interposer](../p4-interposer/) from tipping toward the screen. The interposer's two sockets hold the P4 board firmly, but the interposer's top half stands 6.54 mm off the back of the screen and is held only by the screen header at the bottom. This post, stuck to the interposer with foam tape, rests on the back of the screen and fills that gap. The interposer needs no change.

**Not printed or tested yet.**

## Files

| File | Purpose |
| --- | --- |
| `p4-spacer.stl` | Print one, flat end down, at 0.2 mm layers with no supports. |
| `p4-spacer.step` | The same part as a solid, to open and edit in any CAD tool. |
| `params.py`, `spacer.py` | The source: every dimension and where it comes from, and how the part is built from them ([build123d](https://github.com/gumyr/build123d)). |

## Fitting

You also need double-sided foam mounting tape, about 1 mm thick.

1. Cover the post's flat end, the one that was on the print bed, with a piece of tape. The other end has a bevelled edge.
2. Stick the post on the interposer's screen side, the side with the THIS SIDE FACING SCREEN label: under the square pin at the right end of the top header, halfway down to the white label. Do this before you plug the interposer onto the screen.
3. Plug the interposer onto the screen. The post's bevelled end rests on the back of the screen.

The post is 5.4 mm tall. With tape 1.0 to 1.2 mm thick, post and tape come to 6.4 to 6.6 mm, against the 6.54 mm gap. If they're a little too tall, the foam squashes to fit. If the interposer won't sit fully down on the screen's socket with the post in place, the tape is too thick: use thinner tape, or print the post shorter (`POST_H` in `params.py`).

## Changing it

Change a number in `params.py`, then rebuild. `build.sh` runs the tests and writes the STL and STEP:

    python3.14 -m venv .venv && .venv/bin/pip install -r requirements.txt
    ./build.sh

## Licence

CERN-OHL-S-2.0, like the Macintosh Mini's other hardware. See [`LICENSE`](./LICENSE).
