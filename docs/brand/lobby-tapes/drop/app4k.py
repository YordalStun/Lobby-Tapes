"""The 4K light that came back from the gaming PC (pc/), coloured and packed into the three clips the app plays in the first setup.

  python3 app4k.py <folder with opening.mkv and loop.mkv> <walk-1.mkv> <forest folder> <film4k folder> <out> intro|logo|leg1 ...
  STILLS=0,182,240 writes pictures of those moments of the clip instead.

intro  8.0 s   the tape falls, the camera moves in and waits; its last 58 pictures are the loop's first
logo  12.0 s   the loop behind the choice, three times round, starting where intro ends
leg1   4.8 s   from the moment it stood still at: up from the tape, and the walk to the first stop
"""
import json, os, subprocess, sys, time
import numpy as np, cv2
HERE = os.path.dirname(os.path.abspath(__file__)); IN, WALKMKV, FOREST, F4K, OUT = (os.path.abspath(p) for p in sys.argv[1:6]); NAMES = sys.argv[6:]
os.environ.setdefault("NUMBA_NUM_THREADS", "2"); sys.path[:0] = [HERE, FOREST, F4K]; os.chdir(FOREST); cv2.setNumThreads(2)
import fx, types, fastlook as L
from fromvideo import OFF
from timing import *
C = types.SimpleNamespace(P=fx.P); W, H = 3840, 2304; TAIL = 58; CAM = np.load(os.environ.get("CAMS", HERE + "/pc/data/cams.npy"))
S = lambda x: float(np.clip(x, 0, 1) ** 2 * (3 - 2 * np.clip(x, 0, 1)))


class Film:                                       # the light of any picture of one of these videos, quickest one after the other
    def __init__(s, f): s.f, s.p, s.pos = f, None, None
    def __call__(s, i):
        if s.pos != i:
            if s.p: s.p.kill(); s.p.wait()
            s.p = subprocess.Popen(["ffmpeg", "-v", "error", *(["-ss", f"{(i - .4) / 30:.4f}"] if i else []), "-i", s.f, "-vf", "scale=in_color_matrix=bt709:in_range=pc:flags=accurate_rnd+full_chroma_int", "-f", "rawvideo", "-pix_fmt", "rgb48le", "-"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, bufsize=1 << 22)
        b = s.p.stdout.read(W * H * 6); assert len(b) == W * H * 6, (s.f, i); s.pos = i + 1; o = np.empty((H, W, 3), np.float32); L.light(np.frombuffer(b, np.uint16).reshape(H, W, 3), o, OFF, L.TB); return o


opening, loop, walk = Film(IN + "/opening.mkv"), Film(IN + "/loop.mkv"), Film(WALKMKV)


def held(x, k):                                   # join.py: the walk gets the last of the hand's shake
    if k >= len(CAM) or not np.abs(CAM[k][6:]).max() > 1e-6: return x
    f = 26 / 36 * 16 / 9 * H; ya, pi, ro = np.radians(CAM[k][9:12]); M = cv2.getRotationMatrix2D((W / 2, H / 2), -np.degrees(ro), 1.); M[0, 2] -= ya * f; M[1, 2] += pi * f; return cv2.warpAffine(x, M, (W, H), flags=cv2.INTER_CUBIC, borderMode=cv2.BORDER_REFLECT_101)


def shot(k):                                      # picture k of the whole way, as light
    a = S((k - (LEVEL - 12)) / 12) if k >= WALK else 0.
    if a <= 0: return opening(k)
    m = held(walk(k - WALK), k); return m if a >= 1 else opening(k) * (1 - a) + m * a


def picture(name, i):
    if name == "intro": x = shot(i) if i < HOLD else loop(i - HOLD)
    if name == "logo": x = loop((TAIL + i) % LOOP)
    if name == "leg1": x = shot(HOLD + i)
    y = L.grade16(C, x); f = S(i / 14) if name == "intro" else 1.
    return y if f >= 1 else (y * f).astype(np.uint16)


LONG = dict(intro=HOLD + TAIL, logo=3 * LOOP, leg1=WALK - HOLD + 99)
if __name__ == "__main__":
    os.makedirs(OUT, exist_ok=True)
    for name in NAMES:
        m = LONG[name]; t0 = time.time()
        if os.environ.get("STILLS"):
            for i in map(int, os.environ["STILLS"].split(",")): cv2.imwrite(f"{OUT}/{name}-{i:03d}.png", picture(name, i % m))
            continue
        k = m if name != "leg1" else 60; still = name == "logo"
        p = f"log-level=error:keyint={k}:min-keyint={min(k, 30)}:scenecut=0:open-gop=0:level-idc=5.1:colorprim=bt709:transfer=bt709:colormatrix=bt709:range=limited" + (":ipratio=1.0:pbratio=1.0" if still else "")
        e = subprocess.Popen(["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-f", "rawvideo", "-pix_fmt", "bgr48le", "-s", f"{W}x{H}", "-r", "30", "-i", "-", "-vf", "scale=out_color_matrix=bt709:out_range=tv:flags=lanczos+accurate_rnd+full_chroma_int,format=yuv420p10le",
                              "-c:v", "libx265", "-pix_fmt", "yuv420p10le", "-preset", "medium", "-crf", "19" if still else "20", "-x265-params", p, "-tag:v", "hvc1", "-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709", "-movflags", "+faststart", f"{OUT}/{name}.t.mp4"], stdin=subprocess.PIPE)
        cut = os.environ.get("CUT") if name == "intro" else None      # the splash is cut from some of these (splash.py)
        for i in range(m):
            y = picture(name, i); e.stdin.write(y.tobytes())
            if cut and 31 <= i <= 86: cv2.imwrite(f"{cut}/{i:04d}.png", y)
            if i % 30 == 0: print(name, i, m, round(time.time() - t0), flush=True)
        e.stdin.close(); assert e.wait() == 0; os.replace(f"{OUT}/{name}.t.mp4", f"{OUT}/setup-{name}.mp4"); print("CLIP", name, m, round(os.path.getsize(f"{OUT}/setup-{name}.mp4") / 1e6, 1), "MB", round(time.time() - t0), "s", flush=True)
