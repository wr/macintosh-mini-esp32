#!/usr/bin/env python3
"""Take the setup screen's fonts, Trash and Apple logo from Mac OS 8.1 itself, at build time.

    python3 tools/gen_setup_os8.py OUT_DIR

Writes OUT_DIR/setup_os8.h with Charcoal 12 and Geneva 9 and 12 as bitmap
fonts, the Trash icon and the Apple menu's logo. They come from the same Mac OS 8.1 disk every
Mini downloads (DISK_URL in main/downloads.h, checked against DISK_SHA256),
so none of Apple's files are kept in this repository. The disk's zip is kept
in ~/.cache/macintosh-mini-esp32 (or $MAC_MINI_CACHE) and only the few files
needed are read out of it, without unpacking the whole disk.

Charcoal ships as TrueType only. It's drawn here the way classic Mac OS
draws it: full TrueType hinting (FreeType's classic interpreter), one bit a
pixel, whole-pixel advances from its hdmx table. That needs freetype-py; if
it isn't installed, it goes into a virtual environment in OUT_DIR.

SPDX-License-Identifier: GPL-2.0-or-later
"""
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
import urllib.request
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
FREETYPE_PY = "freetype-py==2.5.1"
SIZES = (("charcoal", "Charcoal", 12), ("geneva12", "Geneva", 12), ("geneva9", "Geneva", 9))
TRASH_ID = -3993
APPLE_ID = -16386  # the Apple menu's logo, a 16x16 icon; the Appearance Extension's is the shaded one Mac OS 8 shows
SPECIAL = {"…": 0xC9, "‘": 0xD4, "’": 0xD5, "“": 0xD2, "”": 0xD3, "•": 0xA5, "–": 0xD0, "—": 0xD1}
CODES = list(range(32, 127)) + sorted(SPECIAL.values())


def need_freetype(out_dir):
    """Re-run this script with a Python that has freetype-py, installing it in OUT_DIR if needed."""
    try:
        import freetype  # noqa: F401
        return
    except ImportError:
        pass
    if os.environ.get("SETUP_OS8_VENV"):
        sys.exit("gen_setup_os8: couldn't install freetype-py")
    venv = os.path.join(out_dir, "venv")
    py = os.path.join(venv, "bin", "python3")
    if not os.path.exists(py) or subprocess.call([py, "-c", "import freetype"], stderr=subprocess.DEVNULL):
        shutil.rmtree(venv, ignore_errors=True)
        try:
            subprocess.check_call([sys.executable, "-m", "venv", venv])
            subprocess.check_call([py, "-m", "pip", "install", "-q", FREETYPE_PY])
        except subprocess.CalledProcessError:
            shutil.rmtree(venv, ignore_errors=True)
            sys.exit("gen_setup_os8: couldn't install %s (it needs the internet once)" % FREETYPE_PY)
    env = dict(os.environ, SETUP_OS8_VENV="1")
    sys.exit(subprocess.call([py, os.path.abspath(__file__)] + sys.argv[1:], env=env))


# ---------------------------------------------------------------- the disk


def disk_source():
    text = open(os.path.join(HERE, "..", "main", "downloads.h")).read()
    defs = dict(re.findall(r'#define (DISK_\w+) (.+)', text))

    def value(expr):  # C string pasting, with macros inside expanded
        return "".join(value(defs[p]) if p in defs else p.strip('"') for p in re.findall(r'"[^"]*"|\w+', expr))

    return value(defs["DISK_URL"]), defs["DISK_SHA256"].strip('"')


def cached_zip():
    url, sha = disk_source()
    cache = os.environ.get("MAC_MINI_CACHE") or os.path.expanduser("~/.cache/macintosh-mini-esp32")
    os.makedirs(cache, exist_ok=True)
    path = os.path.join(cache, url.rsplit("/", 1)[-1])
    if not os.path.exists(path) or sha256(path) != sha:
        print("gen_setup_os8: downloading %s" % url, file=sys.stderr)
        tmp = path + ".part"
        for attempt in range(3):
            try:
                with urllib.request.urlopen(url, timeout=60) as r, open(tmp, "wb") as f:
                    shutil.copyfileobj(r, f, 1 << 20)
                break
            except OSError as e:
                if attempt == 2:
                    sys.exit("gen_setup_os8: couldn't download the Mac OS 8.1 disk: %s" % e)
                print("gen_setup_os8: download failed (%s), trying again" % e, file=sys.stderr)
        if sha256(tmp) != sha:
            os.remove(tmp)
            sys.exit("gen_setup_os8: the Mac OS 8.1 disk didn't match DISK_SHA256")
        os.replace(tmp, path)
    return path


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


class Disk:
    """Reads byte ranges out of the disk image inside the zip, by streaming it."""

    def __init__(self, zip_path):
        self.zip = zipfile.ZipFile(zip_path)
        self.name = next(n for n in self.zip.namelist() if n.lower().endswith(".hda"))

    def read(self, ranges):
        """ranges: [(offset, length)] -> {offset: bytes}"""
        want = sorted(ranges)
        out, pos, i = {}, 0, 0
        with self.zip.open(self.name) as f:
            while i < len(want):
                off, length = want[i]
                if pos < off:
                    skip = off - pos
                    while skip:
                        n = len(f.read(min(skip, 1 << 22)))
                        if not n:
                            raise EOFError
                        skip -= n
                    pos = off
                data = f.read(length)
                out[off] = data
                pos += len(data)
                i += 1
        return out


# ---------------------------------------------------------------- HFS: just enough to find a few files


def hfs_files(disk, wanted):
    """wanted: [(folder path, file name)] -> {(folder, name): resource fork bytes}"""
    mdb = disk.read([(1024, 512)])[1024]
    if mdb[:2] != b"BD":
        sys.exit("gen_setup_os8: no HFS volume on the disk")
    block_size = struct.unpack(">I", mdb[20:24])[0]
    first_block = struct.unpack(">H", mdb[28:30])[0]

    def extents_bytes(rec, length):
        ranges, left = [], length
        for k in range(3):
            start, count = struct.unpack(">HH", rec[k * 4:k * 4 + 4])
            if not count or left <= 0:
                break
            n = min(left, count * block_size)
            ranges.append((first_block * 512 + start * block_size, n))
            left -= n
        if left > 0:
            sys.exit("gen_setup_os8: a file runs past its first three extents")
        return ranges

    cat_len = struct.unpack(">I", mdb[146:150])[0]
    cat_ranges = extents_bytes(mdb[150:162], cat_len)
    got = disk.read(cat_ranges)
    catalog = b"".join(got[off] for off, _ in cat_ranges)
    node_size = struct.unpack(">H", catalog[14 + 18:14 + 20])[0]
    first_leaf = struct.unpack(">I", catalog[14 + 10:14 + 14])[0]

    dirs, files = {}, {}
    node = first_leaf
    while node:
        n = catalog[node * node_size:(node + 1) * node_size]
        flink, _, kind, _, count = struct.unpack(">IIbBH", n[:12])
        for r in range(count):
            off = struct.unpack(">H", n[node_size - 2 * (r + 1):node_size - 2 * r])[0]
            key_len = n[off]
            parent = struct.unpack(">I", n[off + 2:off + 6])[0]
            name = n[off + 7:off + 7 + n[off + 6]].decode("mac_roman")
            data = off + 1 + key_len
            data += data & 1
            rtype = n[data]
            if rtype == 1:
                dirs[(parent, name.lower())] = struct.unpack(">I", n[data + 6:data + 10])[0]
            elif rtype == 2:
                rlen = struct.unpack(">I", n[data + 36:data + 40])[0]
                files[(parent, name.lower())] = extents_bytes(n[data + 86:data + 98], rlen)
        node = flink

    ranges, where = [], {}
    for folder, name in wanted:
        parent = 2  # the root folder
        for part in folder.split("/"):
            parent = dirs[(parent, part.lower())]
        rs = files[(parent, name.lower())]
        where[(folder, name)] = rs
        ranges += rs
    got = disk.read(ranges)
    return {k: b"".join(got[off] for off, _ in rs) for k, rs in where.items()}


def resources(fork):
    """{type: {id: bytes}}"""
    out = {}
    doff, moff, _, mlen = struct.unpack(">IIII", fork[:16])
    m = fork[moff:moff + mlen]
    tlist = struct.unpack(">H", m[24:26])[0]
    tl = m[tlist:]
    for t in range(struct.unpack(">H", tl[:2])[0] + 1):
        rtype, count, ref = struct.unpack(">4sHH", tl[2 + t * 8:10 + t * 8])
        for k in range(count + 1):
            e = tl[ref + k * 12:ref + k * 12 + 12]
            rid = struct.unpack(">h", e[:2])[0]
            off = struct.unpack(">I", e[4:8])[0] & 0xFFFFFF
            ln = struct.unpack(">I", fork[doff + off:doff + off + 4])[0]
            out.setdefault(rtype.decode("mac_roman"), {})[rid] = fork[doff + off + 4:doff + off + 4 + ln]
    return out


# ---------------------------------------------------------------- fonts


def fond_ids(fond):
    n = struct.unpack(">h", fond[52:54])[0] + 1
    return {size: rid for size, style, rid in (struct.unpack(">hhh", fond[54 + k * 6:60 + k * 6]) for k in range(n))
            if style == 0}


def nfnt_glyphs(data):
    """A bitmap font resource -> ({code: (adv, xoff, yoff, rows)}, ascent, descent)"""
    (_, first, last, _, kern, ndescent, _, height, owtloc, ascent, descent, _, rowwords) = \
        struct.unpack(">hhhhhhhhHhhhh", data[:26])
    img = rowwords * 2 * height
    bits = data[26:26 + img]
    n = last - first + 3
    loc = struct.unpack(">%dH" % n, data[26 + img:26 + img + n * 2])
    ow_off = 16 + owtloc * 2
    if ndescent > 0 and 16 + ((ndescent << 16) | owtloc) * 2 + n * 2 <= len(data):
        ow_off = 16 + ((ndescent << 16) | owtloc) * 2
    m = min(n, (len(data) - ow_off) // 2)  # the end marker is sometimes left off
    ow = list(struct.unpack(">%dh" % m, data[ow_off:ow_off + m * 2])) + [-1] * (n - m)
    glyphs, missing = {}, None
    for i in range(n - 1):
        if ow[i] == -1:
            continue
        x0, x1 = loc[i], loc[i + 1]
        rows = [[(bits[r * rowwords * 2 + x // 8] >> (7 - x % 8)) & 1 for x in range(x0, x1)] for r in range(height)]
        g = (ow[i] & 0xFF, (ow[i] >> 8) + kern, -ascent, rows)
        if i == last - first + 1:
            missing = g
        else:
            glyphs[first + i] = g
    return {c: glyphs.get(c, missing) for c in CODES}, ascent, descent


def truetype_glyphs(sfnt, size, out_dir):
    """Charcoal: hinted like classic Mac OS, 1 bit a pixel, hdmx advances."""
    import ctypes
    import freetype
    from freetype import raw
    v = ctypes.c_uint(35)
    raw.FT_Property_Set(freetype.get_handle(), b"truetype", b"interpreter-version", ctypes.byref(v))
    path = os.path.join(out_dir, "charcoal.ttf")
    open(path, "wb").write(sfnt)
    face = freetype.Face(path)
    face.set_pixel_sizes(0, size)
    face.select_charmap(freetype.FT_ENCODING_APPLE_ROMAN)
    hdmx = table(sfnt, b"hdmx")
    widths = {}
    if hdmx:
        records, rec_size = struct.unpack(">hI", hdmx[2:8])
        for k in range(records):
            rec = hdmx[8 + k * rec_size:8 + (k + 1) * rec_size]
            if rec[0] == size:
                widths = rec[2:]
    glyphs = {}
    for code in CODES:
        gi = face.get_char_index(code)
        face.load_glyph(gi, freetype.FT_LOAD_RENDER | freetype.FT_LOAD_TARGET_MONO | freetype.FT_LOAD_MONOCHROME)
        g = face.glyph
        bm = g.bitmap
        rows = [[(bm.buffer[r * bm.pitch + x // 8] >> (7 - x % 8)) & 1 for x in range(bm.width)] for r in range(bm.rows)]
        adv = widths[gi] if gi < len(widths) else (g.advance.x + 32) >> 6
        glyphs[code] = (adv, g.bitmap_left, -g.bitmap_top, rows)
    os.remove(path)
    return glyphs, size, 3


def table(sfnt, tag):
    n = struct.unpack(">H", sfnt[4:6])[0]
    for k in range(n):
        t, _, off, ln = struct.unpack(">4sIII", sfnt[12 + k * 16:28 + k * 16])
        if t == tag:
            return sfnt[off:off + ln]
    return None


# ---------------------------------------------------------------- the Trash


def mac_palette():
    pal = [((5 - i // 36) * 0x33, (5 - (i // 6) % 6) * 0x33, (5 - i % 6) * 0x33) for i in range(215)]
    ramp = [0xEE, 0xDD, 0xBB, 0xAA, 0x88, 0x77, 0x55, 0x44, 0x22, 0x11]
    pal += [(v, 0, 0) for v in ramp] + [(0, v, 0) for v in ramp] + [(0, 0, v) for v in ramp] + [(v, v, v) for v in ramp]
    return pal + [(0, 0, 0)]


def panel(rgb):  # as video_esp32.cpp's rgb565(): 3 bits a channel
    r, g, b = ((v * 7 + 127) // 255 for v in rgb)
    return (r << 13) | (g << 8) | (b << 2)


def icon(colour, mask, n):
    """An n x n 8-bit icon and its 1-bit mask, as a panel palette and indices into it."""
    pal, palette, index, px = mac_palette(), [0], {}, []   # index 0 is transparent, not black
    for y in range(n):
        for x in range(n):
            if not (mask[y * (n // 8) + x // 8] >> (7 - x % 8)) & 1:
                px.append(0)
                continue
            c = panel(pal[colour[y * n + x]])
            if c not in index:
                index[c] = len(palette)
                palette.append(c)
            px.append(index[c])
    return palette, px


def trash(system):
    return icon(system["icl8"][TRASH_ID], system["ICN#"][TRASH_ID][128:], 32)


def apple(appearance):
    return icon(appearance["ics8"][APPLE_ID], appearance["ics#"][APPLE_ID][32:], 16)


# ---------------------------------------------------------------- output


def font_c(name, glyphs, ascent, descent):
    bits, table_ = [], []
    for code in range(256):
        if code not in glyphs:
            table_.append("{0,0,0,0,0,0}")
            continue
        adv, xoff, yoff, rows = glyphs[code]
        h, w = len(rows), len(rows[0]) if rows else 0
        start = len(bits)
        for row in rows:
            for k in range(0, w, 8):
                bits.append(sum(0x80 >> b for b in range(8) if k + b < w and row[k + b]))
        table_.append("{%d,%d,%d,%d,%d,%d}" % (adv, xoff, yoff, w, h, start))
    return ("static const uint8_t %s_bits[%d] = {%s};\n" % (name, max(1, len(bits)), ",".join(map(str, bits)) or "0") +
            "static const setup_glyph_t %s_glyphs[256] = {%s};\n" % (name, ",".join(table_)) +
            "static const setup_mfont_t setup_%s = {%s_glyphs, %s_bits, %d, %d};\n\n" % (name, name, name, ascent, descent))


def main():
    out_dir = sys.argv[1]
    os.makedirs(out_dir, exist_ok=True)
    need_freetype(out_dir)
    url, sha = disk_source()
    out_path = os.path.join(out_dir, "setup_os8.h")
    script = hashlib.sha256(open(os.path.abspath(__file__), "rb").read()).hexdigest()[:16]
    stamp = "/* from %s, %s %s */" % (sha, os.path.basename(__file__), script)
    if os.path.exists(out_path) and stamp in open(out_path).read():
        return
    disk = Disk(cached_zip())
    forks = hfs_files(disk, [("System Folder", "System"), ("System Folder/Fonts", "Charcoal"),
                             ("System Folder/Extensions", "Appearance Extension")])
    system = resources(forks[("System Folder", "System")])
    charcoal = resources(forks[("System Folder/Fonts", "Charcoal")])
    geneva = fond_ids(system["FOND"][3])  # family 3 is Geneva
    fonts = {}
    for cname, family, size in SIZES:
        if family == "Charcoal":
            sfnt = next(iter(charcoal["sfnt"].values()))
            fonts[cname] = truetype_glyphs(sfnt, size, out_dir)
        else:
            rid = geneva[size]
            fonts[cname] = nfnt_glyphs(system.get("NFNT", {}).get(rid) or system["FONT"][rid])
    tpal, tpx = trash(system)
    o = ["/*\n * setup_os8.h - generated at build time by tools/gen_setup_os8.py; not kept in the repo.\n"
         " *\n * Charcoal 12, Geneva 9 and 12, the Trash and the Apple menu's logo, from Mac OS 8.1 (Apple's).\n */\n" + stamp + "\n"
         "#pragma once\n#include \"setup_img.h\"\n\n"]
    for cname, (glyphs, ascent, descent) in fonts.items():
        o.append(font_c(cname, glyphs, ascent, descent))
    o.append("static const uint16_t trash_pal[%d] = {%s};\n" % (len(tpal), ",".join("0x%04x" % v for v in tpal)))
    o.append("static const uint8_t trash_px[1024] = {%s};\n" % ",".join(map(str, tpx)))
    o.append("static const setup_img_t icon_trash = {32, 32, trash_px, trash_pal};\n\n")
    apal, apx = apple(resources(forks[("System Folder/Extensions", "Appearance Extension")]))
    o.append("static const uint16_t apple_pal[%d] = {%s};\n" % (len(apal), ",".join("0x%04x" % v for v in apal)))
    o.append("static const uint8_t apple_px[256] = {%s};\n" % ",".join(map(str, apx)))
    o.append("static const setup_img_t logo_apple = {16, 16, apple_px, apple_pal};\n\n")
    o.append("static const struct { const char *utf8; uint8_t mac; } setup_specials[] = {%s};\n" %
             ",".join('{"%s", 0x%02x}' % (k, v) for k, v in SPECIAL.items()))
    tmp = out_path + ".tmp"
    open(tmp, "w").write("".join(o))
    os.replace(tmp, out_path)


if __name__ == "__main__":
    main()
