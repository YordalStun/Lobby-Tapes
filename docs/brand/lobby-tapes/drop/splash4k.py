"""The splash again, cut from the 4K pictures (app4k.py with CUT=folder), with the movements splash.py found.   splash4k.py splash-moves.npy <pictures> <out.mp4>"""
import subprocess, sys
import cv2, numpy as np
P, J, OUT = np.load(sys.argv[1]), sys.argv[2], sys.argv[3]; A, B = 31, 86; W, H = 1144, 728; cx, cy = 1035, 650; s = 1760 / W
def cut(x, M): Q = np.array([[s, 0, -(cx - W / 2) * s], [0, s, -(cy - H / 2) * s], [0, 0, 1]]) @ np.vstack([M, [0, 0, 1]]) @ np.diag([x.shape[1] and 1920 / x.shape[1], 1152 / x.shape[0], 1]); return cv2.resize(cv2.warpAffine(x, Q[:2], (1760, 1120), flags=cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE), (880, 560), interpolation=cv2.INTER_AREA)
rd = lambda k: cv2.imread(f"{J}/{k:04d}.png", -1).astype(np.float32) / 257
e = np.zeros((2304, 3840), np.float32); cv2.rectangle(e, (120, 120), (3720, 2184), 1, -1); e = cv2.GaussianBlur(e, (0, 0), 36); plate = cut(rd(B), np.float32([[1, 0, 0], [0, 1, 0]]))
p = subprocess.Popen(["ffmpeg", "-y", "-v", "error", "-f", "rawvideo", "-pix_fmt", "bgr24", "-s", "880x560", "-r", "30", "-i", "-", "-vf", "scale=out_color_matrix=bt709:out_range=tv", "-c:v", "libx264", "-crf", "19", "-preset", "slow", "-threads", "1", "-pix_fmt", "yuv420p", "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709", "-movflags", "+faststart", OUT], stdin=subprocess.PIPE)
for n, k in enumerate(range(A, B + 1)):
    M = P[n].reshape(2, 3).astype(float); a = cut(e, M)[..., None]; y = cut(rd(k), M) * a + plate * (1 - a); p.stdin.write((np.clip(y * min(1, (n + 1) / 5), 0, 255) + .5).astype(np.uint8).tobytes())
p.stdin.close(); assert p.wait() == 0
