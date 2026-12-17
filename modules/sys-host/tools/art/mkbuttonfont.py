#!/usr/bin/env python3
# tools/art/mkbuttonfont.py: the button-prompt font sys-host serves as the shared font's button type when the player
# has no console dump. SPDX-License-Identifier: MIT (this generator). The drawings are ours: plain geometry
# (discs, pills, keycaps, a plus, a cross / circle / square / triangle) with letters taken from DejaVu Sans Bold
# (third_party/fonts, Bitstream Vera / DejaVu licence: derived fonts are allowed under another name). No console
# firmware font and no vendor glyph art is read or copied.
#
#   mkbuttonfont.py font  <DejaVuSans-Bold.ttf> <out.ttf> [--set nintendo|xbox|playstation|positional|keyboard]
#   mkbuttonfont.py sheet <DejaVuSans-Bold.ttf> <out-dir>          contact sheets (PNG) of every glyph, per set
#
# One file holds every set (a glyph bank). Only the cmap says which drawing a private-use button code shows, and the
# cmap has a fixed shape (format 4, one segment per code, the glyph picked by idDelta), so choosing a set or following
# a rebinding is a rewrite of 256 uint16 in place: no font tool on the player's machine. The private 'NXBG' table
# lists the bank (family x host button x style, keycaps by USB key usage) and where the idDelta array is.
# Run at OUR release time; the .ttf ships prebuilt. Python 3 standard library only, byte-identical output.
import math
import os
import struct
import sys
import zlib

FAMILIES = ["nintendo", "xbox", "playstation", "positional"]
# host pad buttons by position (the names input-host's pad host codes use for positions)
HOST = ["south", "east", "west", "north", "l1", "r1", "l2", "r2", "back", "start", "guide", "l3", "r3",
        "up", "down", "left", "right", "sl", "sr", "ls", "rs"]
LABEL = {
    "nintendo": {"south": "B", "east": "A", "west": "Y", "north": "X", "l1": "=L", "r1": "=R", "l2": "ZL", "r2": "ZR",
                 "back": "#minus", "start": "#plus", "guide": "HOME", "sl": "SL", "sr": "SR"},
    "xbox": {"south": "A", "east": "B", "west": "X", "north": "Y", "l1": "LB", "r1": "RB", "l2": "LT", "r2": "RT",
             "back": "VIEW", "start": "MENU", "guide": "GUIDE", "sl": "P1", "sr": "P2"},
    "playstation": {"south": "#cross", "east": "#circle", "west": "#square", "north": "#triangle", "l1": "L1",
                    "r1": "R1", "l2": "L2", "r2": "R2", "back": "SHARE", "start": "OPTIONS", "guide": "HOME",
                    "sl": "P1", "sr": "P2"},
    "positional": {"south": "#dot_s", "east": "#dot_e", "west": "#dot_w", "north": "#dot_n", "l1": "L1", "r1": "R1",
                   "l2": "L2", "r2": "R2", "back": "SELECT", "start": "START", "guide": "HOME", "sl": "P1",
                   "sr": "P2"},
}
for _f in FAMILIES:  # the same drawings in every family
    LABEL[_f].update({"l3": "#stick_L3", "r3": "#stick_R3", "ls": "#stick_L", "rs": "#stick_R", "up": "#pad_up",
                      "down": "#pad_down", "left": "#pad_left", "right": "#pad_right"})

# The console button codes (public homebrew documentation): code -> (the game control, filled)
CONTROLS = ["A", "B", "X", "Y", "L", "R", "ZL", "ZR", "SL", "SR", "UP", "DOWN", "LEFT", "RIGHT", "PLUS", "MINUS",
            "HOME"]
SLOTS = {}
for _b, _fill in ((0xE0A0, 0), (0xE0E0, 1)):
    for _i, _c in enumerate(CONTROLS[:10]):
        SLOTS[_b + _i] = (_c, _fill)
for _cp, _c in ((0xE0EA, "UP"), (0xE0EB, "DOWN"), (0xE0EC, "LEFT"), (0xE0ED, "RIGHT"), (0xE0AB, "UP"),
                (0xE0AC, "DOWN"), (0xE0AD, "LEFT"), (0xE0AE, "RIGHT"), (0xE0EF, "PLUS"), (0xE0F0, "MINUS"),
                (0xE0B3, "PLUS"), (0xE0B4, "MINUS"), (0xE0B5, "PLUS"), (0xE0B6, "MINUS"), (0xE0F4, "HOME"),
                (0xE0B9, "HOME")):
    SLOTS[_cp] = (_c, 1)
# the position each control sits at on the console's own pad = the default (by position) binding
DEFAULT_BIND = {"A": "east", "B": "south", "X": "north", "Y": "west", "L": "l1", "R": "r1", "ZL": "l2", "ZR": "r2",
                "SL": "sl", "SR": "sr", "UP": "up", "DOWN": "down", "LEFT": "left", "RIGHT": "right",
                "PLUS": "start", "MINUS": "back", "HOME": "guide"}
# keyboard: USB usage (page 7) -> keycap text; '#...' = a drawn arrow
KEYS = {}
for _i in range(26):
    KEYS[4 + _i] = chr(65 + _i)
for _i in range(9):
    KEYS[0x1E + _i] = str(_i + 1)
KEYS.update({0x27: "0", 0x28: "ENTER", 0x29: "ESC", 0x2A: "BKSP", 0x2B: "TAB", 0x2C: "SPACE", 0x2D: "-", 0x2E: "=",
             0x2F: "[", 0x30: "]", 0x31: "\\", 0x33: ";", 0x34: "'", 0x35: "`", 0x36: ",", 0x37: ".", 0x38: "/",
             0x49: "INS", 0x4A: "HOME", 0x4B: "PGUP", 0x4C: "DEL", 0x4D: "END", 0x4E: "PGDN", 0x4F: "#key_right",
             0x50: "#key_left", 0x51: "#key_down", 0x52: "#key_up", 0xE0: "CTRL", 0xE1: "SHIFT", 0xE2: "ALT",
             0xE4: "CTRL", 0xE5: "SHIFT", 0xE6: "ALT"})
for _i in range(12):
    KEYS[0x3A + _i] = "F%d" % (_i + 1)
for _i in range(9):
    KEYS[0x59 + _i] = "N%d" % (_i + 1)
KEYS[0x62] = "N0"
# the keyboard set's default binding for the sheet (a port's layout gives the real one at run time)
DEMO_KEYS = {"A": 0x0F, "B": 0x0E, "X": 0x0C, "Y": 0x0D, "L": 0x14, "R": 0x08, "ZL": 0x1D, "ZR": 0x06, "SL": 0x1E,
             "SR": 0x1F, "UP": 0x52, "DOWN": 0x51, "LEFT": 0x50, "RIGHT": 0x4F, "PLUS": 0x28, "MINUS": 0x2A,
             "HOME": 0x29}


# ---------------------------------------------------------------- the base font (letters): a small glyf reader
class Base:
    def __init__(self, path):
        d = self.d = open(path, "rb").read()
        self.t = {}
        for i in range(struct.unpack(">H", d[4:6])[0]):
            tag, _, off, ln = struct.unpack(">4sIII", d[12 + 16 * i:28 + 16 * i])
            self.t[tag.decode()] = off
        h = self.t["head"]
        self.upm = struct.unpack(">H", d[h + 18:h + 20])[0]
        self.long_loca = struct.unpack(">h", d[h + 50:h + 52])[0]
        hh = self.t["hhea"]
        self.asc, self.desc = struct.unpack(">hh", d[hh + 4:hh + 8])
        self.nhm = struct.unpack(">H", d[hh + 34:hh + 36])[0]
        self.cap = struct.unpack(">h", d[self.t["OS/2"] + 88:self.t["OS/2"] + 90])[0]
        self.cmap = {}
        c = self.t["cmap"]
        for i in range(struct.unpack(">H", d[c + 2:c + 4])[0]):
            pid, eid, off = struct.unpack(">HHI", d[c + 4 + 8 * i:c + 12 + 8 * i])
            s = c + off
            if pid == 3 and eid == 1 and struct.unpack(">H", d[s:s + 2])[0] == 4:
                n = struct.unpack(">H", d[s + 6:s + 8])[0] // 2
                rd = lambda o, k: struct.unpack(">H", d[o + 2 * k:o + 2 * k + 2])[0]
                e, st, dl, ro = s + 14, s + 16 + 2 * n, s + 16 + 4 * n, s + 16 + 6 * n
                for k in range(n):
                    for cp in range(rd(st, k), min(rd(e, k), 0xFFFE) + 1):
                        if rd(ro, k) == 0:
                            g = (cp + rd(dl, k)) & 0xFFFF
                        else:
                            g = rd(ro + 2 * k + rd(ro, k) + 2 * (cp - rd(st, k)), 0)
                            g = (g + rd(dl, k)) & 0xFFFF if g else 0
                        self.cmap[cp] = g
        if self.cap <= 0:  # an old OS/2 table: measure the H
            self.cap = int(max(p[1] for c in self.contours(self.cmap[72]) for p in c))

    def adv(self, g):
        o = self.t["hmtx"] + 4 * min(g, self.nhm - 1)
        return struct.unpack(">H", self.d[o:o + 2])[0]

    def contours(self, g):
        d, lo = self.d, self.t["loca"]
        if self.long_loca:
            a, b = struct.unpack(">II", d[lo + 4 * g:lo + 4 * g + 8])
        else:
            a, b = (2 * v for v in struct.unpack(">HH", d[lo + 2 * g:lo + 2 * g + 4]))
        if a == b:
            return []
        p = self.t["glyf"] + a
        nc = struct.unpack(">h", d[p:p + 2])[0]
        p += 10
        if nc < 0:  # composite: offsets and plain scales only
            out = []
            while True:
                fl, gi = struct.unpack(">HH", d[p:p + 4])
                p += 4
                if fl & 1:
                    dx, dy = struct.unpack(">hh", d[p:p + 4]); p += 4
                else:
                    dx, dy = struct.unpack(">bb", d[p:p + 2]); p += 2
                sx = sy = 1.0
                if fl & 8:
                    sx = sy = struct.unpack(">h", d[p:p + 2])[0] / 16384; p += 2
                elif fl & 0x40:
                    sx, sy = (v / 16384 for v in struct.unpack(">hh", d[p:p + 4])); p += 4
                elif fl & 0x80:
                    raise SystemExit("base glyph %d: 2x2 composite not supported" % g)
                out += [[(x * sx + dx, y * sy + dy, on) for x, y, on in c] for c in self.contours(gi)]
                if not fl & 0x20:
                    return out
        ends = struct.unpack(">%dH" % nc, d[p:p + 2 * nc])
        p += 2 * nc
        p += 2 + struct.unpack(">H", d[p:p + 2])[0]
        n, flags = ends[-1] + 1, []
        while len(flags) < n:
            f = d[p]; p += 1
            flags.append(f)
            if f & 8:
                flags += [f] * d[p]; p += 1
        xs, v = [], 0
        for f in flags:
            if f & 2:
                v += d[p] if f & 16 else -d[p]; p += 1
            elif not f & 16:
                v += struct.unpack(">h", d[p:p + 2])[0]; p += 2
            xs.append(v)
        ys, v = [], 0
        for f in flags:
            if f & 4:
                v += d[p] if f & 32 else -d[p]; p += 1
            elif not f & 32:
                v += struct.unpack(">h", d[p:p + 2])[0]; p += 2
            ys.append(v)
        out, s = [], 0
        for e in ends:
            out.append([(xs[i], ys[i], flags[i] & 1) for i in range(s, e + 1)])
            s = e + 1
        return out


# ---------------------------------------------------------------- geometry: contours are [(x, y, on_curve)]
def area(c):
    return sum(c[i][0] * c[(i + 1) % len(c)][1] - c[(i + 1) % len(c)][0] * c[i][1] for i in range(len(c)))


def solid(c):  # TrueType: a filled contour runs clockwise (negative area with y up)
    return c[::-1] if area(c) > 0 else c


def hole(c):
    return c[::-1] if area(c) < 0 else c


def arc(cx, cy, r, a0, a1, n):  # on-curve points with one control point between each pair; the last point is left out
    out, rc = [], r / math.cos((a1 - a0) / n / 2)
    for k in range(n):
        a, m = a0 + (a1 - a0) * k / n, a0 + (a1 - a0) * (k + 0.5) / n
        out += [(cx + r * math.cos(a), cy + r * math.sin(a), 1), (cx + rc * math.cos(m), cy + rc * math.sin(m), 0)]
    return out


def circle(cx, cy, r):
    return arc(cx, cy, r, 0, 2 * math.pi, 8)


def rrect(x0, y0, x1, y1, r):
    q = math.pi / 2
    c = arc(x1 - r, y1 - r, r, 0, q, 2) + [(x1 - r, y1, 1)] + arc(x0 + r, y1 - r, r, q, 2 * q, 2) + [(x0, y1 - r, 1)]
    return c + arc(x0 + r, y0 + r, r, 2 * q, 3 * q, 2) + [(x0 + r, y0, 1)] + arc(x1 - r, y0 + r, r, 3 * q, 4 * q, 2) + \
        [(x1, y0 + r, 1)]


def poly(pts, cx=0, cy=0, rot=0.0):
    c, s = math.cos(rot), math.sin(rot)
    return [(cx + x * c - y * s, cy + x * s + y * c, 1) for x, y in pts]


def plus(R, w):  # a plus sign: arm half-width w, reach R
    return [(w, R), (w, w), (R, w), (R, -w), (w, -w), (w, -R), (-w, -R), (-w, -w), (-R, -w), (-R, w), (-w, w), (-w, R)]


def tri(r, a):  # a triangle with its tip at angle a
    return [(r * math.cos(a + k * 2 * math.pi / 3), r * math.sin(a + k * 2 * math.pi / 3)) for k in range(3)]


class Art:
    def __init__(self, base):
        self.b = base
        self.upm = base.upm
        self.size = int(self.upm * 0.86)          # button height
        self.r = self.size / 2
        self.cy = (base.asc + base.desc) / 2 + self.upm * 0.02
        self.gap = self.upm // 10
        self.st = self.r * 0.15                   # stroke

    def text(self, s, cx, cy, height):
        sc = height / self.b.cap
        x = cx - sum(self.b.adv(self.b.cmap[ord(ch)]) for ch in s) * sc / 2
        out = []
        for ch in s:
            g = self.b.cmap[ord(ch)]
            out += [[(x + px * sc, cy - height / 2 + py * sc, on) for px, py, on in c] for c in self.b.contours(g)]
            x += self.b.adv(g) * sc
        return out

    def text_w(self, s, height):
        return sum(self.b.adv(self.b.cmap[ord(ch)]) for ch in s) * height / self.b.cap

    def mark(self, name, cx, cy):
        # the drawing inside a disc or keycap: [(contour, +1 ink / -1 gap)]
        r, st = self.r, self.st
        if name == "plus":
            return [(poly(plus(r * 0.52, st * 0.8), cx, cy), 1)]
        if name == "minus":
            return [(poly([(-r * 0.52, st * 0.8), (r * 0.52, st * 0.8), (r * 0.52, -st * 0.8), (-r * 0.52, -st * 0.8)], cx, cy), 1)]
        if name == "cross":
            return [(poly(plus(r * 0.62, st * 0.62), cx, cy, math.pi / 4), 1)]
        if name == "circle":
            return [(circle(cx, cy, r * 0.5), 1), (circle(cx, cy, r * 0.5 - st * 1.1), -1)]
        if name == "square":
            s, t = r * 0.44, r * 0.44 - st * 1.1
            return [(poly([(-s, -s), (s, -s), (s, s), (-s, s)], cx, cy), 1), (poly([(-t, -t), (t, -t), (t, t), (-t, t)], cx, cy), -1)]
        if name == "triangle":
            return [(poly(tri(r * 0.62, math.pi / 2), cx, cy - r * 0.1), 1),
                    (poly(tri(r * 0.62 - st * 2.2, math.pi / 2), cx, cy - r * 0.1), -1)]
        if name.startswith("key_"):   # an arrow: a stem and a head
            a = {"right": 0, "up": 1, "left": 2, "down": 3}[name[4:]] * math.pi / 2
            return [(poly([(-r * 0.5, st * 0.6), (0, st * 0.6), (0, r * 0.38), (r * 0.5, 0), (0, -r * 0.38), (0, -st * 0.6),
                           (-r * 0.5, -st * 0.6)], cx, cy, a), 1)]
        raise KeyError(name)

    def glyph(self, label, filled):
        r, st, cy, size = self.r, self.st, self.cy, self.size
        cons = []   # final contours

        def put(c, ink):
            cons.append(solid(c) if ink > 0 else hole(c))

        def put_text(s, cx, h, ink):
            for c in self.text(s, cx, cy, h):
                cons.append(c if ink > 0 else c[::-1])

        if label.startswith("#pad_"):     # a d-pad: the arm to press is solid and a little larger, the other arms an outline
            adv = size + self.gap
            cx = adv / 2
            a = {"right": 0, "up": 1, "left": 2, "down": 3}[label[5:]] * math.pi / 2
            Rp, wp = r, r * 0.41          # the pressed arm: about +14% reach and width (it keeps the button height)
            R, w = r * 0.88, r * 0.36     # the hub and the other three arms
            s = st * (1.3 if filled else 1.0)   # no arrow; the filled style only has the heavier line
            i, o = w - s, R - s
            put(poly([(w, R), (w, wp), (Rp, wp), (Rp, -wp), (w, -wp), (w, -R), (-w, -R), (-w, -w), (-R, -w), (-R, w),
                      (-w, w), (-w, R)], cx, cy, a), 1)
            put(poly([(i, o), (i, -o), (-i, -o), (-i, -i), (-o, -i), (-o, i), (-i, i), (-i, o)], cx, cy, a), -1)
            return cons, adv
        if label.startswith("#dot_"):     # four positions in a diamond, no ring around the group: the one to press is solid
            adv = size + self.gap         # and larger; the others are small rings (outline) or small dots (filled)
            cx = adv / 2
            for k, (dx, dy) in zip("nesw", ((0, 1), (1, 0), (0, -1), (-1, 0))):
                x, y = cx + dx * r * 0.60, cy + dy * r * 0.60
                if label[5] == k:
                    put(circle(x, y, r * 0.38), 1)
                elif filled:
                    put(circle(x, y, r * 0.22), 1)
                else:
                    put(circle(x, y, r * 0.27), 1)
                    put(circle(x, y, r * 0.27 - st * 0.85), -1)
            return cons, adv
        if label.startswith("#stick_"):   # a stick seen from above: rim and cap
            adv = size + self.gap
            cx = adv / 2
            put(circle(cx, cy, r), 1)
            put(circle(cx, cy, r - st), -1)
            s = label[7:]
            if len(s) > 1:                # pressed (L3 / R3): rim and cap merge into one solid disc, so the text has room
                cons.pop()
                put_text(s, cx, size * 0.34, -1)
            elif filled:                  # filled style: a solid cap
                put(circle(cx, cy, r * 0.70), 1)
                put_text(s, cx, size * 0.42, -1)
            else:
                put(circle(cx, cy, r * 0.70), 1)
                put(circle(cx, cy, r * 0.70 - st), -1)
                put_text(s, cx, size * 0.34, 1)
            return cons, adv
        if label.startswith("#") or len(label) == 1:   # a round button
            adv = size + self.gap
            cx = adv / 2
            put(circle(cx, cy, r), 1)
            if not filled:
                put(circle(cx, cy, r - st), -1)
            ink = -1 if filled else 1
            if label.startswith("#"):
                for c, s in self.mark(label[1:], cx, cy):
                    put(c, s * ink)
            else:
                put_text(label, cx, size * 0.52, ink)
            return cons, adv
        # a pill: shoulder buttons ("=L": a one-letter shoulder) and the worded ones
        label = label.lstrip("=")
        h = size * (0.44 if len(label) <= 2 else 0.30)
        w = max(size * 1.25, self.text_w(label, h) + size * 0.6)
        adv = int(w + self.gap)
        x0 = (adv - w) / 2
        put(rrect(x0, cy - r, x0 + w, cy + r, r * 0.999), 1)
        if not filled:
            put(rrect(x0 + st, cy - r + st, x0 + w - st, cy + r - st, r - st), -1)
        put_text(label, adv / 2, h, -1 if filled else 1)
        return cons, adv

    def keycap(self, label, filled):
        r, st, cy, size = self.r, self.st, self.cy, self.size
        cons = []
        h = size * (0.50 if len(label) == 1 else 0.40 if len(label) == 2 else 0.28)
        w = size if label.startswith("#") else max(size, self.text_w(label, h) + size * 0.42)
        adv = int(w + self.gap)
        x0 = (adv - w) / 2
        cons.append(solid(rrect(x0, cy - r, x0 + w, cy + r, r * 0.30)))
        if not filled:
            cons.append(hole(rrect(x0 + st, cy - r + st, x0 + w - st, cy + r - st, r * 0.30 - st * 0.6)))
        if label.startswith("#"):
            for c, s in self.mark(label[1:], adv / 2, cy):
                cons.append(hole(c) if filled else solid(c))
        else:
            for c in self.text(label, adv / 2, cy, h):
                cons.append(c[::-1] if filled else c)
        return cons, adv

    def hexring(self, v):
        adv = self.size + self.gap
        cx = adv / 2
        return [solid(circle(cx, self.cy, self.r)), hole(circle(cx, self.cy, self.r - self.st * 0.6))] + \
            self.text("%02X" % v, cx, self.cy, self.size * 0.30), adv


# ---------------------------------------------------------------- the bank and the cmap
def build_bank(base):
    art = Art(base)
    names, glyphs = [".notdef"], {".notdef": ([], base.upm // 2)}

    def add(name, g):
        names.append(name)
        glyphs[name] = ([[(int(round(x)), int(round(y)), on) for x, y, on in c] for c in g[0]], int(g[1]))

    for fam in FAMILIES:
        for hb in HOST:
            for fill in (0, 1):
                add("%s.%s.%d" % (fam, hb, fill), art.glyph(LABEL[fam][hb], fill))
    for u in sorted(KEYS):
        for fill in (0, 1):
            add("key.%02X.%d" % (u, fill), art.keycap(KEYS[u], fill))
    for fill in (0, 1):
        add("none.%d" % fill, art.glyph("?", fill))
    for v in range(256):
        add("hex.%02X" % v, art.hexring(v))
    return names, glyphs


def cmap_for(names, set_name, bind=None, keys=None):
    # code -> glyph name: the drawing of the host control bound to the control the code names
    bind = bind or DEFAULT_BIND
    out = {}
    for cp in range(0xE000, 0xE100):
        if cp not in SLOTS:
            out[cp] = "hex.%02X" % (cp & 0xFF)
            continue
        ctl, fill = SLOTS[cp]
        if set_name == "keyboard":
            u = (keys or DEMO_KEYS).get(ctl)
            out[cp] = "key.%02X.%d" % (u, fill) if u in KEYS else "none.%d" % fill
        else:
            out[cp] = "%s.%s.%d" % (set_name, bind[ctl], fill) if ctl in bind else "none.%d" % fill
    return out


def pad4(b):
    return b + b"\0" * (-len(b) % 4)


def checksum(b):
    b = pad4(b)
    return sum(struct.unpack(">%dI" % (len(b) // 4), b)) & 0xFFFFFFFF


def write_font(base, names, glyphs, cmap, path):
    gid = {n: i for i, n in enumerate(names)}
    glyf, loca, hmtx = b"", [], b""
    bb = [0, 0, 0, 0]
    max_pts = max_con = adv_max = 0
    for n in names:
        cons, adv = glyphs[n]
        loca.append(len(glyf))
        xmin = 0
        if cons:
            pts = [p for c in cons for p in c]
            xs, ys = [p[0] for p in pts], [p[1] for p in pts]
            xmin = min(xs)
            bb = [min(bb[0], xmin), min(bb[1], min(ys)), max(bb[2], max(xs)), max(bb[3], max(ys))]
            max_pts, max_con = max(max_pts, len(pts)), max(max_con, len(cons))
            rec = struct.pack(">hhhhh", len(cons), xmin, min(ys), max(xs), max(ys))
            e = -1
            for c in cons:
                e += len(c)
                rec += struct.pack(">H", e)
            rec += struct.pack(">H", 0) + bytes(p[2] for p in pts)
            rec += b"".join(struct.pack(">h", xs[i] - (xs[i - 1] if i else 0)) for i in range(len(xs)))
            rec += b"".join(struct.pack(">h", ys[i] - (ys[i - 1] if i else 0)) for i in range(len(ys)))
            glyf += pad4(rec)
        hmtx += struct.pack(">Hh", adv, xmin)
        adv_max = max(adv_max, adv)
    loca.append(len(glyf))
    ng = len(names)
    codes = sorted(cmap)
    seg = len(codes) + 1
    es = max(k for k in range(16) if (1 << k) <= seg)
    sub = struct.pack(">HHHHHHH", 4, 16 + 8 * seg, 0, 2 * seg, 2 << es, es, 2 * seg - (2 << es))
    sub += struct.pack(">%dH" % seg, *codes, 0xFFFF) + b"\0\0" + struct.pack(">%dH" % seg, *codes, 0xFFFF)
    delta_at = 12 + len(sub)    # from the cmap table's start
    sub += struct.pack(">%dH" % seg, *[(gid[cmap[c]] - c) & 0xFFFF for c in codes], 1) + b"\0\0" * seg
    t_cmap = struct.pack(">HHHHI", 0, 1, 3, 1, 12) + sub

    def name_rec(strings):
        recs, data = b"", b""
        for pid, eid, lid, enc in ((1, 0, 0, "latin-1"), (3, 1, 0x409, "utf-16-be")):
            for nid, s in sorted(strings.items()):
                b = s.encode(enc)
                recs += struct.pack(">HHHHHH", pid, eid, lid, nid, len(b), len(data))
                data += b
        return struct.pack(">HHH", 0, 2 * len(strings), 6 + 24 * len(strings)) + recs + data

    t_name = name_rec({0: "Drawings: the sys-host authors (CC BY 4.0). Letters: DejaVu Sans Bold, see the DejaVu licence.",
                       1: "Syshost Buttons", 2: "Regular", 3: "Syshost Buttons 1", 4: "Syshost Buttons",
                       5: "Version 1.0", 6: "SyshostButtons-Regular"})
    t_head = struct.pack(">IIIIHHqqhhhhHHhhh", 0x10000, 0x10000, 0, 0x5F0F3CF5, 0x000B, base.upm, 0, 0, *bb, 0, 8, 2, 1, 0)
    t_hhea = struct.pack(">IhhhHhhhhhhhhhhhH", 0x10000, base.asc, base.desc, 0, adv_max, bb[0], 0, bb[2], 1, 0, 0, 0, 0, 0, 0, 0, ng)
    t_maxp = struct.pack(">IHHHHHHHHHHHHHH", 0x10000, ng, max_pts, max_con, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0)
    t_os2 = struct.pack(">HhHHH10hh10s4I4sHHHhhhHHIIhhHHH", 4, adv_max, 700, 5, 0, *([base.upm // 2] * 4 + [0] * 4 + [50, 300]),
                        0, b"\0" * 10, 0, 1 << 28, 0, 0, b"NXGL", 0x40, 0xE000, 0xE0FF, base.asc, base.desc, 0, base.asc,
                        -base.desc, 1, 0, base.cap * 3 // 4, base.cap, 0, 0, 1)
    t_post = struct.pack(">IIhhIIIII", 0x30000, 0, -150, 100, 0, 0, 0, 0, 0)
    # NXBG 1: families, host buttons, keys, then gids [family][host][style], keys (usage, gid outline, gid filled),
    # the two 'none' gids, the first hex gid, 256 x (control or 0xFF, style), the default host button per control
    nx = struct.pack(">4sHHHHHI", b"NXBG", 1, len(FAMILIES), len(HOST), len(KEYS), len(CONTROLS), delta_at)
    for fam in FAMILIES:
        for hb in HOST:
            nx += struct.pack(">HH", gid["%s.%s.0" % (fam, hb)], gid["%s.%s.1" % (fam, hb)])
    for u in sorted(KEYS):
        nx += struct.pack(">HHH", u, gid["key.%02X.0" % u], gid["key.%02X.1" % u])
    nx += struct.pack(">HHH", gid["none.0"], gid["none.1"], gid["hex.00"])
    for cp in range(0xE000, 0xE100):
        nx += bytes([CONTROLS.index(SLOTS[cp][0]), SLOTS[cp][1]]) if cp in SLOTS else b"\xff\0"
    nx += bytes(HOST.index(DEFAULT_BIND[c]) for c in CONTROLS)
    tables = {"NXBG": nx, "OS/2": t_os2, "cmap": t_cmap, "glyf": glyf, "head": t_head, "hhea": t_hhea, "hmtx": hmtx,
              "loca": struct.pack(">%dI" % len(loca), *loca), "maxp": t_maxp, "name": t_name, "post": t_post}
    tags = sorted(tables)
    n = len(tags)
    es = max(k for k in range(16) if (1 << k) <= n)
    out = struct.pack(">IHHHH", 0x10000, n, 16 << es, es, 16 * n - (16 << es))
    off, body, head_at = 12 + 16 * n, b"", 0
    for tg in tags:
        if tg == "head":
            head_at = off + len(body)
        out += struct.pack(">4sIII", tg.encode(), checksum(tables[tg]), off + len(body), len(tables[tg]))
        body += pad4(tables[tg])
    out = bytearray(out + body)
    out[head_at + 8:head_at + 12] = struct.pack(">I", (0xB1B0AFBA - checksum(bytes(out))) & 0xFFFFFFFF)
    with open(path, "wb") as f:
        f.write(out)
    return len(out)


# ---------------------------------------------------------------- contact sheets: a small rasteriser, PNG out
def flatten(c, n=5):
    ex, L = [], len(c)
    for i in range(L):
        x, y, on = c[i]
        x2, y2, on2 = c[(i + 1) % L]
        ex.append((x, y, on))
        if not on and not on2:
            ex.append(((x + x2) / 2, (y + y2) / 2, 1))
    s = next(i for i, p in enumerate(ex) if p[2])
    ex = ex[s:] + ex[:s]
    out, i, L = [], 0, len(ex)
    while i < L:
        p, q = ex[i], ex[(i + 1) % L]
        if q[2]:
            out.append((p[0], p[1])); i += 1
        else:
            e = ex[(i + 2) % L]
            for k in range(n):
                t = k / n
                out.append(((1 - t) ** 2 * p[0] + 2 * t * (1 - t) * q[0] + t * t * e[0],
                            (1 - t) ** 2 * p[1] + 2 * t * (1 - t) * q[1] + t * t * e[1]))
            i += 2
    return out


class Canvas:
    SS = 4

    def __init__(self, w, h, bg=30):
        self.w, self.h = w, h
        self.px = bytearray([bg]) * (w * h)

    def draw(self, cons, scale, ox, oy, level=255):
        # font units -> pixels: X = ox + x * scale, Y = oy - y * scale (oy = the baseline); non-zero winding
        S = self.SS
        edges = []
        for c in cons:
            p = [((ox + x * scale) * S, (oy - y * scale) * S) for x, y in flatten(c)]
            for i in range(len(p)):
                (x0, y0), (x1, y1) = p[i], p[(i + 1) % len(p)]
                if y0 != y1:
                    d = 1 if y1 > y0 else -1
                    if d < 0:
                        x0, y0, x1, y1 = x1, y1, x0, y0
                    edges.append((y0, y1, x0, (x1 - x0) / (y1 - y0), d))
        if not edges:
            return
        ya, yb = max(0, int(min(e[0] for e in edges)) // S), min(self.h, int(max(e[1] for e in edges)) // S + 1)
        for py in range(ya, yb):
            acc = {}
            for sy in range(S):
                yc = py * S + sy + 0.5
                xs = sorted((e[2] + (yc - e[0]) * e[3], e[4]) for e in edges if e[0] <= yc < e[1])
                wnd, prev = 0, 0
                for x, d in xs:
                    if wnd:
                        a, b = max(0, int(prev + 0.5)), min(self.w * S, int(x + 0.5))
                        fa, fb = a // S, b // S
                        if fa == fb:
                            acc[fa] = acc.get(fa, 0) + (b - a)
                        else:
                            acc[fa] = acc.get(fa, 0) + (fa + 1) * S - a
                            for k in range(fa + 1, fb):
                                acc[k] = acc.get(k, 0) + S
                            if b > fb * S:
                                acc[fb] = acc.get(fb, 0) + b - fb * S
                    wnd += d
                    prev = x
            row = py * self.w
            for x, v in acc.items():
                if 0 <= x < self.w:
                    o = self.px[row + x]
                    self.px[row + x] = o + (level - o) * min(v, S * S) // (S * S)

    def save(self, path):
        raw = b"".join(b"\0" + bytes(self.px[y * self.w:(y + 1) * self.w]) for y in range(self.h))

        def chunk(t, d):
            return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))

        with open(path, "wb") as f:
            f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", self.w, self.h, 8, 0, 0, 0, 0)) +
                    chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def sheet(base, glyphs, items, title, path, cols=8, em=64):
    # items: [(glyph name or None, caption)]
    art = Art(base)
    cw, ch, top = 168, 112, 44
    rows = (len(items) + cols - 1) // cols
    cv = Canvas(cols * cw + 16, top + rows * ch + 8)
    sc = em / base.upm
    tw = art.text_w(title, base.cap)
    cv.draw(art.text(title, tw / 2, base.cap / 2, base.cap), 15 / base.cap, 12, 28, 235)
    for i, (name, cap) in enumerate(items):
        x0, y0 = 8 + (i % cols) * cw, top + (i // cols) * ch
        if name:
            cons, adv = glyphs[name]
            cv.draw(cons, sc, x0 + (cw - adv * sc) / 2, y0 + 62)
        if cap:
            cv.draw(art.text(cap, 0, base.cap / 2, base.cap), 9.5 / base.cap, x0 + cw / 2, y0 + (60 if not name else 100), 170)
    cv.save(path)


def main():
    if len(sys.argv) < 4 or sys.argv[1] not in ("font", "sheet"):
        raise SystemExit(__doc__ or "usage: mkbuttonfont.py font|sheet <base.ttf> <out>")
    base = Base(sys.argv[2])
    names, glyphs = build_bank(base)
    if sys.argv[1] == "font":
        st = sys.argv[5] if len(sys.argv) > 5 and sys.argv[4] == "--set" else "nintendo"
        n = write_font(base, names, glyphs, cmap_for(names, st), sys.argv[3])
        print("wrote %s: %d glyphs, %d bytes, cmap = %s" % (sys.argv[3], len(names), n, st))
        return
    out = sys.argv[3]
    os.makedirs(out, exist_ok=True)
    for fam in FAMILIES:
        items = [("%s.%s.%d" % (fam, hb, fill), "%s %s" % (hb, "filled" if fill else "outline")) for fill in (0, 1) for hb in HOST]
        sheet(base, glyphs, items, "Set: %s (every host button, outline then filled)" % fam, os.path.join(out, "set-%s.png" % fam), cols=7)
    items = [("key.%02X.%d" % (u, fill), "key %02X %s" % (u, "filled" if fill else "outline")) for fill in (0, 1) for u in sorted(KEYS)]
    sheet(base, glyphs, items, "Set: keyboard keycaps (by USB key usage, outline then filled)", os.path.join(out, "set-keyboard.png"), cols=10)
    # what a game's prompt shows: one row per console control, one column per set (default by-position binding)
    sets = FAMILIES + ["keyboard"]
    items = [(None, "console control")] + [(None, s) for s in sets]
    for ctl in CONTROLS:
        for fill in (0, 1):
            cp = next((c for c in sorted(SLOTS) if SLOTS[c] == (ctl, fill)), None)
            if cp is None:
                continue
            items.append((None, "%s %s U+%04X" % (ctl, "filled" if fill else "outline", cp)))
            items += [(cmap_for(names, s)[cp], "") for s in sets]
    sheet(base, glyphs, items, "Prompt matrix: what each console button code shows per set (by-position binding; keyboard = sample keys)",
          os.path.join(out, "prompt-matrix.png"), cols=6)
    items = [("hex.%02X" % v, "unmapped code %02X" % v) for v in (0x00, 0xC1, 0xFF)] + [("none.0", "unbound"), ("none.1", "unbound filled")]
    sheet(base, glyphs, items, "Fallbacks: unmapped codes (hex ring) and unbound controls", os.path.join(out, "set-fallbacks.png"), cols=5)
    print("sheets in", out)


if __name__ == "__main__":
    main()
