# SPDX-License-Identifier: CERN-OHL-S-2.0
"""Every dimension of the P4 spacer, in mm.

The P4 board is held firmly by the interposer's two sockets, but the
interposer's upper half floats off the screen's board, held only by the screen
header at the bottom. One printed post, stuck to the interposer's screen side
with foam tape, rests on the back of the screen and stops the stack tipping
toward it. No board change: it sits on bare solder mask.

Z = 0 is the print bed, which is the flat end that takes the tape and sticks to
the interposer. The other end rests on the screen.

X and Y below are the interposer's KiCad coordinates (rev 2027.01, seen from the
screen side, y down).
"""

# --- the gap the post fills ---------------------------------------------------

SCREEN_SOCKET_H = 3.9
"""The screen's 40-pin socket, measured on a real screen from the back of its
board (2026-11-30). Waveshare's 3D model of the 2.8-inch DPI LCD says 4.0."""
J3_PLASTIC = 2.54
"""The interposer's screen header (Liansheng PH-00695): its plastic stands 2.54
off the board and rests on the screen's socket, its 3 mm pins all the way in.
From the datasheet, LCSC C2685180."""
GAP = SCREEN_SOCKET_H + J3_PLASTIC
"""From the back of the screen's board to the interposer's screen-side face:
6.44."""
TAPE = 1.0
"""Double-sided foam mounting tape, about 1 mm thick."""

# --- the part -----------------------------------------------------------------

POST_H = 5.4
"""About 1.0 less than the gap, so 1.0 to 1.2 mm tape makes a stack of 6.4 to
6.6: about right with 1.0 mm tape, and thicker foam squashes to fit."""
POST_D = 8.0
"""A round puck, wide enough to stand steady on the tape."""
CHAMFER = 0.4
"""Round the edge of the end that rests on the screen, so it has no sharp rim.
The bed end stays flat for the tape."""

# --- where it goes ------------------------------------------------------------

CENTRE_X = 144.87
"""Straight under J4's pin 1, the square pad at the right-hand end of the top
header."""
J4_PAD_EDGE_Y = 57.745
"""The lower edge of J4's lower row of pads (centres at 56.895, pads 1.7 wide)."""
LABEL_TOP_Y = 72.07
"""The top of the white THIS SIDE FACING SCREEN label."""
CENTRE_Y = (J4_PAD_EDGE_Y + LABEL_TOP_Y) / 2
"""Halfway between J4's pads and the label: 64.91."""
BOARD_RIGHT_X = 151.90
"""The interposer's right-hand edge."""
J3_Y = 101.27
"""The screen header's centre line, which is the screen's socket's centre line."""
SCREEN_H = 48.0
"""The screen module's height, from Waveshare's 3D model."""
SOCKET_UP = 4.0
"""The screen's socket is centred this far up from its bottom edge, from
Waveshare's 3D model."""
SCREEN_TOP_Y = J3_Y + SOCKET_UP - SCREEN_H
"""Where the screen's top edge falls on the interposer: 57.27. Waveshare's model
shows nothing on the back of the screen's board near the post: its only parts
there are the socket and two small ones near the middle, about 7 mm away."""
