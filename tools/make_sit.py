#!/usr/bin/env python3
"""Pack the Mac OS software and its Read Me into a StuffIt archive.

    python3 tools/make_sit.py OUT.sit README.txt FILE.bin...

Each FILE.bin is a MacBinary file, as Rez writes them (mac/build.sh); the
Read Me (UTF-8 text, after its SPDX line) becomes a SimpleText document. The archive is StuffIt's
classic format (1.5), which every StuffIt Expander opens, with nothing
compressed: the files are small. The items sit at the top of the archive;
StuffIt Expander 5 puts them in a folder named after it.

SPDX-License-Identifier: GPL-2.0-or-later
"""
import os
import struct
import sys
import time

MAC_EPOCH = 2082844800  # seconds from 1904 to 1970


def crc16(data):
    """CRC-16 as StuffIt uses it (the ARC one: 0xA001 reflected, starting at 0)"""
    crc = 0
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def macbinary(path):
    """A MacBinary file -> (name, type, creator, Finder flags, created, modified, data, resources)"""
    b = open(path, "rb").read()
    if len(b) < 128 or b[0] != 0 or not 1 <= b[1] <= 63:
        sys.exit("make_sit: %s isn't MacBinary" % path)
    name = b[2:2 + b[1]]
    ftype, creator = b[65:69], b[69:73]
    flags = (b[73] << 8) | b[101]
    dlen, rlen, created, modified = struct.unpack(">IIII", b[83:99])
    data = b[128:128 + dlen]
    roff = 128 + (dlen + 127) // 128 * 128
    rsrc = b[roff:roff + rlen]
    return name, ftype, creator, flags, created, modified, data, rsrc


def entry(name, ftype, creator, flags, created, modified, data, rsrc):
    """One file, stored: a 112-byte header, its resource fork, then its data fork"""
    head = struct.pack(">BBB63s4s4sHIIIIIIHH6x", 0, 0, len(name), name, ftype, creator, flags & ~0x0100, created,
                       modified, len(rsrc), len(data), len(rsrc), len(data), crc16(rsrc), crc16(data))
    return head + struct.pack(">H", crc16(head)) + rsrc + data


def main():
    out, readme, *bins = sys.argv[1:]
    stamp = int(os.environ.get("SOURCE_DATE_EPOCH", time.time())) + MAC_EPOCH
    text = open(readme, encoding="utf-8").read().replace("\r\n", "\n")
    if text.startswith("SPDX-"):
        text = text.split("\n", 1)[1].lstrip("\n")
    text = text.replace("\n", "\r").encode("mac_roman")
    items = [macbinary(p) for p in bins]
    items.append((b"Read Me", b"TEXT", b"ttxt", 0, stamp, stamp, text, b""))
    body = b"".join(entry(*i) for i in items)
    # Signature, number of items, length, signature, then version 1 and zeros. With
    # version 2, as later StuffIts wrote, Expander 5.5 called the archive damaged or
    # kept reading the first item over again.
    head = b"SIT!" + struct.pack(">HI", len(items), 22 + len(body)) + b"rLau" + struct.pack(">BBIH", 1, 0, 0, 0)
    with open(out, "wb") as f:
        f.write(head + body)


if __name__ == "__main__":
    main()
