#!/usr/bin/env python3
"""Render a `tmux capture-pane -e -p` dump (SGR colours) to a PNG.

usage: ansi2png.py DUMP PNG COLS ROWS [light]
"""
import re
import sys
import unicodedata

from PIL import Image, ImageDraw, ImageFont

FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"
FONT_B = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf"
SIZE = 15
BG = (24, 26, 33)
FG = (204, 208, 216)

BASE16 = [
    (0, 0, 0), (205, 49, 49), (13, 188, 121), (229, 229, 16),
    (36, 114, 200), (188, 63, 188), (17, 168, 205), (229, 229, 229),
    (102, 102, 102), (241, 76, 76), (35, 209, 139), (245, 245, 67),
    (59, 142, 234), (214, 112, 214), (41, 184, 219), (255, 255, 255),
]


def c256(n):
    if n < 16:
        return BASE16[n]
    if n < 232:
        n -= 16
        steps = [0, 95, 135, 175, 215, 255]
        return (steps[n // 36], steps[(n // 6) % 6], steps[n % 6])
    v = 8 + (n - 232) * 10
    return (v, v, v)


def parse(text):
    rows = []
    for line in text.split("\n"):
        cells = []
        st = {"fg": None, "bg": None, "bold": False, "rev": False, "dim": False}
        i = 0
        while i < len(line):
            m = re.match(r"\x1b\[([0-9;:]*)m", line[i:])
            if m:
                params = [int(p) if p else 0 for p in re.split(r"[;:]", m.group(1))] or [0]
                k = 0
                while k < len(params):
                    p = params[k]
                    if p == 0:
                        st = {"fg": None, "bg": None, "bold": False, "rev": False, "dim": False}
                    elif p == 1:
                        st["bold"] = True
                    elif p == 2:
                        st["dim"] = True
                    elif p == 7:
                        st["rev"] = True
                    elif p == 22:
                        st["bold"] = st["dim"] = False
                    elif p == 27:
                        st["rev"] = False
                    elif 30 <= p <= 37:
                        st["fg"] = BASE16[p - 30]
                    elif 90 <= p <= 97:
                        st["fg"] = BASE16[p - 90 + 8]
                    elif 40 <= p <= 47:
                        st["bg"] = BASE16[p - 40]
                    elif 100 <= p <= 107:
                        st["bg"] = BASE16[p - 100 + 8]
                    elif p == 39:
                        st["fg"] = None
                    elif p == 49:
                        st["bg"] = None
                    elif p in (38, 48):
                        key = "fg" if p == 38 else "bg"
                        if params[k + 1] == 5:
                            st[key] = c256(params[k + 2])
                            k += 2
                        elif params[k + 1] == 2:
                            st[key] = tuple(params[k + 2:k + 5])
                            k += 4
                    k += 1
                i += m.end()
                continue
            m = re.match(r"\x1b[^a-zA-Z]*[a-zA-Z]", line[i:])
            if m:
                i += m.end()
                continue
            ch = line[i]
            cells.append((ch, dict(st)))
            if unicodedata.east_asian_width(ch) in ("W", "F"):
                cells.append(("", dict(st)))
            i += 1
        rows.append(cells)
    while rows and not rows[-1]:
        rows.pop()
    return rows


def main(src, dst, cols, nrows):
    rows = parse(open(src, encoding="utf-8", errors="replace").read())
    font = ImageFont.truetype(FONT, SIZE)
    bold = ImageFont.truetype(FONT_B, SIZE)
    cw = round(font.getlength("M"))
    ch = SIZE + 4
    pad = 12
    img = Image.new("RGB", (cols * cw + 2 * pad, nrows * ch + 2 * pad), BG)
    d = ImageDraw.Draw(img)
    for y, cells in enumerate(rows[:nrows]):
        for x, (c, st) in enumerate(cells[:cols]):
            fg = st["fg"] or FG
            bg = st["bg"]
            if st["rev"]:
                fg, bg = (bg or BG), fg
            if st["dim"]:
                fg = tuple((a + b) // 2 for a, b in zip(fg, BG))
            px, py = pad + x * cw, pad + y * ch
            if bg:
                d.rectangle([px, py, px + cw - 1, py + ch - 1], fill=bg)
            if not c or c == " ":
                continue
            o = ord(c)
            # block elements and box drawing: draw so they tile without gaps
            if 0x2581 <= o <= 0x2588:
                h = round(ch * (o - 0x2580) / 8)
                d.rectangle([px, py + ch - h, px + cw - 1, py + ch - 1], fill=fg)
                continue
            if 0x2589 <= o <= 0x258F:
                w = round(cw * (0x2590 - o) / 8)
                d.rectangle([px, py, px + w - 1, py + ch - 1], fill=fg)
                continue
            if o == 0x2500:
                d.line([px, py + ch // 2, px + cw, py + ch // 2], fill=fg)
                continue
            if o == 0x2502:
                d.line([px + cw // 2, py, px + cw // 2, py + ch], fill=fg)
                continue
            if o in (0x251C, 0x2514, 0x252C, 0x2534, 0x253C, 0x2524, 0x250C, 0x2510, 0x2518):
                mx, my = px + cw // 2, py + ch // 2
                up = o in (0x251C, 0x2514, 0x2534, 0x253C, 0x2524, 0x2518)
                down = o in (0x251C, 0x252C, 0x253C, 0x2524, 0x250C, 0x2510)
                left = o in (0x252C, 0x2534, 0x253C, 0x2524, 0x2510, 0x2518)
                right = o in (0x251C, 0x2514, 0x252C, 0x2534, 0x253C, 0x250C)
                if up:
                    d.line([mx, py, mx, my], fill=fg)
                if down:
                    d.line([mx, my, mx, py + ch], fill=fg)
                if left:
                    d.line([px, my, mx, my], fill=fg)
                if right:
                    d.line([mx, my, px + cw, my], fill=fg)
                continue
            d.text((px, py + 1), c, font=bold if st["bold"] else font, fill=fg)
    img.save(dst)


if __name__ == "__main__":
    # optional 5th argument "light": a light terminal (dark text on white),
    # for themes that leave the terminal's default colours in place
    if len(sys.argv) > 5 and sys.argv[5] == "light":
        BG = (250, 250, 247)
        FG = (40, 42, 46)
    main(sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4]))
