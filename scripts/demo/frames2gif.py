#!/usr/bin/env python3
"""Turn timestamped tmux captures (NNNNN.txt + NNNNN.t) into an animated GIF.

Identical consecutive frames are merged and their time added up, so the GIF
keeps the real pacing of the recording.
"""
import glob
import os
import sys

from PIL import Image

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import ansi2png  # noqa: E402


def render(path, cols, rows):
    tmp = path + ".png"
    ansi2png.main(path, tmp, cols, rows)
    return Image.open(tmp).convert("RGB")


def main(frames_dir, out, cols, rows):
    txts = sorted(glob.glob(os.path.join(frames_dir, "*.txt")))
    shots = []
    for t in txts:
        with open(t, encoding="utf-8", errors="replace") as f:
            text = f.read()
        with open(t[:-4] + ".t") as f:
            when = float(f.read())
        if shots and shots[-1][1] == text:
            continue
        shots.append((t, text, when))
    if not shots:
        sys.exit("no frames")
    images, durations = [], []
    for i, (path, _, when) in enumerate(shots):
        nxt = shots[i + 1][2] if i + 1 < len(shots) else when + 2.0
        ms = max(60, int(round((nxt - when) * 1000 / 10)) * 10)
        images.append(render(path, cols, rows))
        durations.append(ms)
    # one shared palette keeps colours stable and the file small
    # built from a strip of sampled frames, so every scene's colours are in
    w, h = images[0].size
    sample = images[:: max(1, len(images) // 16)]
    strip = Image.new("RGB", (w, h * len(sample)))
    for k, im in enumerate(sample):
        strip.paste(im, (0, k * h))
    pal = strip.quantize(colors=192, method=Image.Quantize.MEDIANCUT)
    frames = [im.quantize(palette=pal, dither=Image.Dither.NONE) for im in images]
    frames[0].save(out, save_all=True, append_images=frames[1:],
                   duration=durations, loop=0, optimize=True, disposal=1)
    print(f"{out}: {len(frames)} frames, {sum(durations) / 1000:.1f} s")


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4]))
