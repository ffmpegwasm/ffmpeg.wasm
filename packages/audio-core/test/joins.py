"""Are the places where separately encoded segments meet as good as the rest?

  python3 joins.py <host> <ffmpeg> <work dir> <music>...

Encodes real music in segments, and in one go with the command line. Compares
how far each is from the original, AAC frame by AAC frame. The start is moved
so that the joins fall on many different places.
"""
import os
import subprocess
import sys

import numpy as np

HOST, FFMPEG, DIR = sys.argv[1:4]
SEGMENT = 27 * 16
DELAY = 2048
OFFSETS = 12

os.makedirs(DIR, exist_ok=True)
path = lambda name: os.path.join(DIR, name)


def ffmpeg(*args):
    return subprocess.run([FFMPEG, "-v", "error", "-y", *args], capture_output=True, check=True).stdout


def pcm(name, *args):
    return np.frombuffer(ffmpeg("-i", name, "-ar", "44100", "-ac", "2", *args, "-f", "f32le", "-"), np.float32).reshape(-1, 2)


def error_db(name, original):
    """Error of each frame relative to the music around it, which hides it."""
    decoded = pcm(name)[DELAY:][: len(original)]
    n = len(decoded) // 1024 * 1024
    frames = lambda x: (x[:n].astype(float) ** 2).mean(axis=1).reshape(-1, 1024).mean(axis=1)
    level = np.convolve(frames(original), np.ones(5) / 5, "same")
    return 10 * np.log10((frames(decoded - original[: len(decoded)]) + 1e-10) / (level + 1e-8))


music = np.concatenate([pcm(name) for name in sys.argv[4:]])
print(f"{len(music) / 44100:.0f} s of music")
at_joins, elsewhere, absolute = [], [], []
for i in range(OFFSETS):
    part = music[i * SEGMENT * 1024 // OFFSETS:]
    part.tofile(path("in.f32"))
    ffmpeg("-f", "f32le", "-ar", "44100", "-ac", "2", "-i", path("in.f32"), "-c:a", "pcm_f32le", path("in.wav"))
    ffmpeg("-i", path("in.wav"), "-c:a", "libfdk_aac", "-b:a", "160k", "-movflags", "cmaf", "-frag_duration", "10000000", path("whole.mp4"))
    subprocess.run([HOST, path("in.wav"), path("segments.mp4")], check=True, capture_output=True)
    segments = error_db(path("segments.mp4"), part)
    extra = segments - error_db(path("whole.mp4"), part)
    join = np.zeros(len(extra), bool)
    for frame in range(SEGMENT, len(extra) - 3, SEGMENT):
        join[frame - 3: frame + 3] = True
    at_joins.append(extra[join])
    elsewhere.append(extra[~join])
    absolute.append(segments[join].max() - np.percentile(segments, 99))

at_joins, elsewhere = np.concatenate(at_joins), np.concatenate(elsewhere)
print(f"{len(at_joins) // 6} joins. Extra error in dB against encoding in one go:")
for name, x in (("at joins", at_joins), ("elsewhere", elsewhere)):
    print(f"  {name:10} mean {x.mean():+.3f}  95% {np.percentile(x, 95):+.2f}  99% {np.percentile(x, 99):+.2f}  worst {x.max():+.2f}")
ok = at_joins.max() <= max(elsewhere.max(), 1) and at_joins.mean() < 0.1
print("ok" if ok else "FAIL")
sys.exit(not ok)
