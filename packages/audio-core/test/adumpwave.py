"""Checks the adumpwave filter against an independent calculation.

  python3 adumpwave.py <ffmpeg>

<ffmpeg> is a native build of the fork with the lavfi device enabled.
"""
import subprocess
import sys

import numpy as np

FFMPEG = sys.argv[1]
POINTS = 1800
RATE = 44100
# Level changes every fraction of a second, so misplaced points show up.
SIGNAL = "(0.02+0.9*abs(sin(t*1.7)*sin(t*0.31)))*(random({c})*2-1)"
failures = 0


def run(source, *args, filters=""):
    cmd = [FFMPEG, "-v", "error", "-f", "lavfi", "-i", source, "-af", filters, *args]
    done = subprocess.run(cmd, capture_output=True)
    if done.returncode:
        raise RuntimeError(done.stderr.decode()[-800:])
    return done.stdout


def points(source, options=""):
    out = run(source, "-f", "null", "/dev/null", filters=f"aformat=flt,adumpwave=w={POINTS}{options}:f=-")
    return np.array([float(v) for v in out.decode().strip().split(",")])


def expected(source, channels):
    pcm = np.frombuffer(run(source, "-f", "f32le", "-c:a", "pcm_f32le", "-", filters="aformat=flt"), np.float32)
    level = np.zeros(len(pcm))
    loud = np.abs(pcm) > 0.001
    level[loud] = (np.log10(np.abs(pcm[loud])) / 3 + 1) ** 2
    level = level.reshape(-1, channels).mean(axis=1)
    edges = np.arange(POINTS + 1) * len(level) / POINTS
    # The integral of the level up to each edge, which may fall inside a sample.
    total = np.concatenate([[0], np.cumsum(level)])
    at = np.interp(edges, np.arange(len(total)), total)
    p = np.minimum(np.sqrt(np.maximum(np.diff(at), 0) / np.diff(edges)), 1)
    return p / p.max() if p.max() > 0 else p


def check(name, ok, detail=""):
    global failures
    failures += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {name} {detail}")


def source(seconds, layout="stereo", channels=2):
    exprs = "|".join(SIGNAL.format(c=c) for c in range(channels))
    return f"aevalsrc={exprs}:c={layout}:s={RATE}:d={seconds}"


for seconds in (0.01, 0.5, 2.5, 3, 30, 240, 1200):
    src = source(seconds)
    error = np.abs(points(src) - expected(src, 2))
    check(f"{seconds} s stereo", len(error) == POINTS and error.max() < 0.006, f"max {error.max():.5f} mean {error.mean():.6f}")

for layout, channels in (("mono", 1), ("5.1", 6)):
    src = source(20, layout, channels)
    error = np.abs(points(src) - expected(src, channels))
    check(f"20 s {layout}", error.max() < 0.006, f"max {error.max():.5f}")

# An explicit n that divides the input exactly is the same as working it out.
src = source(40 * POINTS / RATE * 25)
error = np.abs(points(src) - points(src, ":n=1000"))
check("automatic equals explicit n", error.max() < 0.006, f"max {error.max():.5f}")

check("silence is all zeros", not points(f"aevalsrc=0|0:s={RATE}:d=5").any())

# One-bit dither, at -90 dBFS, after a loud second: the quiet part must look quiet.
quiet = points(f"aevalsrc='if(lt(t,1),0.5*sin(440*2*PI*t),(random(0)-0.5)/16384)':s={RATE}:d=10")
check("dither is drawn as silence", quiet[400:].max() == 0, f"max {quiet[400:].max():.3f}")

# n far too small for the input: the points are full early and the rest is ignored.
check("n too small", len(points(source(2), ":n=5")) == POINTS)

sys.exit(failures > 0)
