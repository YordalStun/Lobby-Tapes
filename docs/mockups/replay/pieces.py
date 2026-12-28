#!/usr/bin/env python3
"""How each theme's instant replay opens: cuts the pieces out of the theme's own films and writes replay.png and replay.json.

  python3 docs/mockups/replay/pieces.py          (needs ffmpeg, numpy, scipy and Pillow; then run tools/make-theme-index.py)

The films between the pages hold masks with whatever passes in front of the page (docs/THEMES.md). That's what is cut out here.
"""
import json, math, pathlib, subprocess
import numpy as np
from PIL import Image
from scipy import ndimage as nd

THEMES = pathlib.Path(__file__).resolve().parents[3] / "themes"

def frame(film, t):
    d = subprocess.run(["ffmpeg", "-v", "error", "-ss", str(t), "-i", str(THEMES / film), "-frames:v", "1", "-f", "rawvideo", "-pix_fmt", "rgb24", "-"], capture_output=True, check=True).stdout
    a = np.frombuffer(d, np.uint8).reshape(1350, 1600, 3).astype(float)
    mask = lambda x: np.array(Image.fromarray(a[900:, x:x + 800, 1].astype(np.uint8)).resize((1600, 900), 3)).astype(float)
    return a[:900], mask(0), mask(800)

def picture(rgb, alpha):
    return Image.fromarray(np.dstack([np.clip(rgb, 0, 255), np.clip(alpha, 0, 1) * 255]).astype(np.uint8))

def leaves():
    out = []
    for t in (0.4, 0.45, 0.95):
        c, l, r = frame("forest/library-game.mp4", t)
        m = l if t < 0.6 else r
        a = np.clip((np.clip(1 - m / np.percentile(m, 90), 0, 1) - 0.2) / 0.6, 0, 1)
        lab, _ = nd.label(a > 0.4)
        for i, (y, x) in enumerate(nd.find_objects(lab)):
            if (lab[y, x] == i + 1).sum() < 2500 or x.start < 7 or y.stop >= 893:
                continue
            y, x = slice(y.start - 6, y.stop + 6), slice(x.start - 6, x.stop + 6)
            out.append(picture(c[y, x] * 1.25, a[y, x] * nd.binary_dilation(lab[y, x] == i + 1, iterations=5)))
    return sorted(out, key=lambda p: -p.width * p.height)[:5]

def shoal():
    c, l, r = frame("deep-sea/library-game.mp4", 0.62)
    a = np.clip((np.clip((255 - l - r) / 255, 0, 1) - 0.12) / 0.76, 0, 1)
    xs = np.where(a.max(0) > 0.5)[0]
    a[:14] *= np.linspace(0, 1, 14)[:, None]      # the film ends there: no straight edge
    a[-14:] *= np.linspace(1, 0, 14)[:, None]
    p = picture(c * 1.45 + 6, a).crop((int(xs.min()), 0, int(xs.max()) + 1, 900))
    return p.resize((1000, round(1000 * p.height / p.width)), Image.LANCZOS)

def sheet(pics):
    w = sum(p.width + 4 for p in pics)
    s, x, at = Image.new("RGBA", (w, max(p.height for p in pics)), (0, 0, 0, 0)), 0, []
    for p in pics:
        s.paste(p, (x, 0))
        at.append([x, 0, p.width, p.height])
        x += p.width + 4
    return s, at

def ease(x):  # a gust: quick at once, then it lets go
    return 1 - (1 - x) ** 1.7

def way(n, f):
    return [[round(v, 4) for v in (i / n, *f(i / n))] for i in range(n + 1)]

def write(theme, pics, make):
    s, at = sheet(pics)
    s.save(THEMES / theme / "replay.png", optimize=True)
    (THEMES / theme / "replay.json").write_text(json.dumps(make(at), indent=1) + "\n", encoding="utf-8")
    print(theme, s.size, (THEMES / theme / "replay.png").stat().st_size // 1024, "KB")

def forest(at):
    p = []
    for i in range(11):  # from the lower left to the upper right, turning over
        x0, y0 = -0.22 + (i * 37 % 100) / 100 * 0.62, 0.50 + (i * 53 % 100) / 100 * 0.75
        x1, y1 = x0 + 1.05, y0 - 0.95 - (i % 3) * 0.12
        size, turn = 0.085 + (i * 29 % 60) / 900, 150 + (i * 71 % 150)
        fade = lambda t: min(1, t / 0.15, (1 - t) / 0.25)
        p.append({"at": at[i % len(at)], "time": [round(i * 0.026, 3), round(0.6 + i % 3 * 0.09, 2)],
                  "way": way(12, lambda t: (x0 + (x1 - x0) * ease(t), y0 + (y1 - y0) * ease(t) + 0.05 * math.sin(t * 7 + i), size, -120 + turn * 2 * t, max(0, fade(t))))})
    for a, x, y, size, turn in ((0, -0.004, 0.640, 0.140, 0), (2, 0.036, 0.745, 0.082, 24)):  # these two stay
        p.append({"at": at[a], "time": [0.12 + a * 0.03, 0.72], "stays": True,
                  "way": way(12, lambda t: (x - 0.42 * (1 - ease(t)), y - 0.40 * (1 - ease(t)) ** 1.3, size, turn - 190 * (1 - ease(t)), min(1, t / 0.2)))})
    return {"reveal": [0.05, 0.30], "pieces": p}

def sea(at):
    return {"across": True, "reveal": [0.20, 0.34], "pieces": [
        {"at": at[0], "time": [0, 0.80], "way": way(8, lambda t: (-0.62 + 2.24 * t, 0.5, 1.14, 0, 1))}]}

write("forest", leaves(), forest)
write("deep-sea", [shoal()], sea)
