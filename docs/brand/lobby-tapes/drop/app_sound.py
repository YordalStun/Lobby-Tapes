"""The sounds of the app's own clips (app4k.py): the same as sound.py, but without the forest, which the app plays by itself.

  python3 app_sound.py <recordings folder> <old setup-leg1.wav> <out folder>      writes intro.wav and leg1.wav
"""
import os, re, sys
import numpy as np
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE); src = open(HERE + "/sound.py").read()
def make(out, seconds, what):
    head, tail = src[:src.index("bed = rd(BED)")], src[src.index("t = np.arange(N)"):]; sys.argv = ["sound.py", REC, "", LEG, out, str(seconds)]
    exec(head + what + tail.replace("np.clip(t / .5, 0, 1) * ", ""), {"__name__": "x"})
REC, LEG, OUT = sys.argv[1:4]
make(OUT + "/intro.wav", 8.0, src[src.index("A, C, Z = HIT"):src.index("t = np.arange(N)")].replace("def ", "def "))
make(OUT + "/leg1.wav", 6.95, "leg = rd(LEG); put(leg, (WALK - HOLD) / 30 - .5, 1.)\n")
