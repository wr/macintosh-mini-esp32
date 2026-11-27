#!/usr/bin/env python3
"""Talk to a running Macintosh Mini ESP32 over its USB cable.

    python3 tools/mac.py shot screen.png     save what the Mac shows
    python3 tools/mac.py click 20 10         click at a point (Mac pixels)
    python3 tools/mac.py move 320 240
    python3 tools/mac.py key 36              press an ADB key (36 = Return)
    python3 tools/mac.py type "System"       type text (US keyboard)
    python3 tools/mac.py cmd o               press Command-O
    python3 tools/mac.py log 30              print 30 seconds of the board's log
    python3 tools/mac.py wifi                save a Wi-Fi network (asks for the name and password)
    python3 tools/mac.py tz EST5EDT,M3.2.0,M11.1.0   set the time zone
    python3 tools/mac.py net                 Wi-Fi and clock status

Needs pyserial. Opening the port leaves the board running: both control lines
are set together, so the USB-serial bridge never pulses reset.

SPDX-License-Identifier: GPL-2.0-or-later
"""
import argparse
import base64
import fcntl
import glob
import re
import struct
import sys
import termios
import time
import zlib

import serial

BAUD = int(__import__("os").environ.get("MAC_BAUD", "921600"))


class _QuietPort(serial.Serial):
    """Change DTR and RTS in one ioctl; toggling them one at a time resets the P4."""

    def _update_dtr_state(self):
        bits = (termios.TIOCM_DTR if self._dtr_state else 0) | (termios.TIOCM_RTS if self._rts_state else 0)
        fcntl.ioctl(self.fd, termios.TIOCMSET, struct.pack("I", bits))

    _update_rts_state = _update_dtr_state


def open_port(path):
    port = _QuietPort()
    port.port = path or (sorted(glob.glob("/dev/cu.usbmodem*")) + [None])[0]
    if not port.port:
        sys.exit("No board found on USB.")
    port.baudrate = BAUD
    port.timeout = 0.2
    port.dtr = False
    port.rts = False
    port.open()
    # The bridge drops the first bytes after the port opens; send a blank line first.
    time.sleep(0.3)
    port.write(b"\n")
    time.sleep(0.1)
    return port


def command(port, text, wait=10.0):
    port.reset_input_buffer()
    port.write((text + "\n").encode())
    end = time.time() + wait
    buf = b""
    while time.time() < end:
        buf += port.read(4096)
        if b"@OK" in buf or b"@PONG" in buf:
            return True
    return False


def write_png(path, width, height, rgb_rows):
    raw = b"".join(b"\x00" + row for row in rgb_rows)
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(raw, 6)))
        f.write(chunk(b"IEND", b""))


def rgb565(v):
    return bytes((((v >> 11) & 31) * 255 // 31, ((v >> 5) & 63) * 255 // 63, (v & 31) * 255 // 31))


def shot(port, path):
    port.reset_input_buffer()
    port.write(b"shot\n")
    end = time.time() + 90
    head, data, buf = None, [], b""
    while time.time() < end:
        buf += port.read(65536)
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            line = line.strip()
            if line.startswith(b"@SHOT"):
                head = [int(x) for x in line.split()[1:]]
            elif line.startswith(b"@D ") and head:
                data.append(base64.b64decode(line[3:]))
            elif line.startswith(b"@END") and head:
                return save_shot(path, head, b"".join(data))
            elif line.startswith(b"@ERR"):
                sys.exit(line.decode())
    sys.exit("No screenshot came back.")


def save_shot(path, head, blob):
    width, height, bits, row_bytes = head
    palette = [rgb565(v) for v in struct.unpack("<256H", blob[:512])]
    pixels = blob[512:]
    rows = []
    for y in range(height):
        src = pixels[y * row_bytes:(y + 1) * row_bytes].ljust(row_bytes, b"\0")
        if bits == 16:
            row = b"".join(rgb565(((p >> 10 & 31) << 11) | ((p >> 5 & 31) << 6) | (p & 31))
                           for p in struct.unpack(">%dH" % width, src[:width * 2]))
        else:
            per = 8 // bits
            mask = (1 << bits) - 1
            row = b"".join(palette[(src[x // per] >> (8 - bits - (x % per) * bits)) & mask] for x in range(width))
        rows.append(row)
    write_png(path, width, height, rows)
    print("wrote %s (%dx%d, %d-bit)" % (path, width, height, bits))


def ask(port, line, wait=20.0):
    """Send one line, wait for its own @OK or @ERR line. True on @OK, or the
    offset from an "@AT n" reply."""
    port.write((line + "\n").encode())
    end = time.time() + wait
    buf = b""
    while time.time() < end:
        buf += port.read(256)
        lines = buf.split(b"\n")
        for l in lines[:-1]:
            if l.strip() == b"@OK":
                return True
            if l.startswith(b"@AT "):
                return int(l.split()[1])
            if l.startswith(b"@ERR"):
                return False
    print("\nNo answer from the board. Last output:", buf[-200:].decode(errors="replace"))
    return False


def radio(port, path):
    """Show the C5's firmware version, or update it from a .bin over the USB link."""
    port.reset_input_buffer()
    if not path:
        port.write(b"radio version\n")
        end = time.time() + 5
        buf = b""
        while time.time() < end and b"@RADIO" not in buf:
            buf += port.read(256)
        line = [l for l in buf.split(b"\n") if l.startswith(b"@RADIO")]
        print("Radio firmware:", line[0][7:].decode() if line else "no answer")
        return
    data = open(path, "rb").read()
    if not ask(port, "radio begin", 30):
        sys.exit("The radio didn't start the update.")
    chunk = 1024
    i, tries = 0, 0
    while i < len(data):
        piece = data[i:i + chunk]
        result = ask(port, "radio data %d %d %s" % (i, len(piece), base64.b64encode(piece).decode()), 10)
        if result is True:
            i += len(piece)
            tries = 0
        elif result is not False and isinstance(result, int):
            i = result          # the board is somewhere else; carry on from there
        else:
            tries += 1      # the radio is busy (erasing flash): wait and send the same chunk again
            if tries > 30:
                sys.exit("Update stopped at %d of %d bytes; the radio keeps its old firmware." % (i, len(data)))
            time.sleep(2)
        pct = 100 * i // len(data)
        if pct != getattr(radio, "_last", -1) and pct % 2 == 0:
            radio._last = pct
            print("%s %3d%%" % (time.strftime("%H:%M:%S"), pct), flush=True)
    print()
    if not ask(port, "radio end", 60):
        sys.exit("The radio didn't accept the new firmware; it keeps the old one.")
    print("Updated. The board is restarting.")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--port")
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("shot").add_argument("png")
    for name in ("click", "move"):
        s = sub.add_parser(name)
        s.add_argument("x", type=int)
        s.add_argument("y", type=int)
    for name in ("key", "keydown", "keyup"):
        sub.add_parser(name).add_argument("code", type=int)
    sub.add_parser("type").add_argument("text")
    sub.add_parser("cmd").add_argument("letter")
    sub.add_parser("chime")
    sub.add_parser("pintest").add_argument("seconds", type=float, help="watch the dial and button pins this long")
    sub.add_parser("press").add_argument("code", type=int, help="1 = right button (shut down), 2 = left (restart), 3 = left held 10 s (setup)")
    sub.add_parser("wifi").add_argument("ssid", nargs="?")
    sub.add_parser("tz").add_argument("tz")
    sub.add_parser("net")
    r = sub.add_parser("radio")
    r.add_argument("bin", nargs="?", help="ESP-Hosted firmware for the C5 (network_adapter.bin); omit to show the version")
    sub.add_parser("down")
    sub.add_parser("up")
    sub.add_parser("log").add_argument("seconds", type=float)
    a = p.parse_args()
    port = open_port(a.port)
    if a.cmd == "shot":
        shot(port, a.png)
    elif a.cmd == "wifi":
        import getpass
        if not a.ssid:
            a.ssid = input("Wi-Fi network name: ").strip()
        password = getpass.getpass("Password for %s (blank if open): " % a.ssid)
        line = "wifi %s %s" % (a.ssid.encode().hex(), password.encode().hex())
        if not command(port, line.rstrip()):
            sys.exit("The board didn't save the network.")
        print("Saved. The board is joining %s." % a.ssid)
    elif a.cmd == "pintest":
        port.write(b"pintest on\n")
        end = time.time() + a.seconds
        buf = b""
        while time.time() < end:
            buf += port.read(256)
            while b"\n" in buf:
                l, buf = buf.split(b"\n", 1)
                if l.startswith(b"@PIN"):
                    print(time.strftime("%H:%M:%S"), l[1:].decode(errors="replace"), flush=True)
        port.write(b"pintest off\n")
        time.sleep(0.3)
    elif a.cmd == "radio":
        radio(port, a.bin)
    elif a.cmd == "net":
        port.reset_input_buffer()
        port.write(b"net\n")
        end = time.time() + 5
        buf = b""
        while time.time() < end and b"@NET" not in buf:
            buf += port.read(4096)
        line = [l for l in buf.split(b"\n") if l.startswith(b"@NET")]
        print(line[0][5:].decode() if line else "No answer.")
    elif a.cmd == "chime":
        # The board may download the chosen chime first, and answers once it has
        # played; the answer can land in the middle of a log line
        port.reset_input_buffer()
        port.write(b"chime\n")
        end = time.time() + 120
        buf = b""
        while time.time() < end:
            buf += port.read(256)
            done = re.search(rb"@(OK|ERR) ?([^\r\n]*)\r?\n", buf)
            if done:
                if done.group(1) == b"ERR":
                    sys.exit(done.group(2).decode(errors="replace"))
                break
        else:
            sys.exit("The board didn't answer.")
    elif a.cmd == "log":
        end = time.time() + a.seconds
        while time.time() < end:
            sys.stdout.write(port.read(4096).decode("utf-8", "replace"))
            sys.stdout.flush()
    else:
        args = [str(v) for k, v in vars(a).items() if k in ("x", "y", "code", "text", "letter", "tz")]
        ok = command(port, " ".join([a.cmd] + args))
        if not ok:
            sys.exit("The board didn't answer.")


if __name__ == "__main__":
    main()
