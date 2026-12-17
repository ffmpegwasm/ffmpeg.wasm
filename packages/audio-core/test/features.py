"""Compares the features with librosa's, on the same 22.05 kHz mono samples.

  python3 features.py <host> <ffmpeg> <work dir> <audio file>...
"""
import json
import os
import subprocess
import sys

import librosa
import numpy as np

HOST, FFMPEG, DIR = sys.argv[1:4]
COLUMNS = 171
failures = 0

os.makedirs(DIR, exist_ok=True)
path = lambda name: os.path.join(DIR, name)


def contrast(S):
    """librosa's, but for the top_db that looks at the whole file."""
    original = librosa.feature.spectral.power_to_db
    librosa.feature.spectral.power_to_db = lambda x: original(x, top_db=None)
    try:
        return librosa.feature.spectral_contrast(S=S, sr=22050)
    finally:
        librosa.feature.spectral.power_to_db = original


def expected(y):
    S = np.abs(librosa.stft(y))
    mel = librosa.power_to_db(librosa.feature.melspectrogram(S=S**2, sr=22050), top_db=None)
    onset = librosa.onset.onset_strength(S=mel, sr=22050)
    return {
        "log-mel": mel,
        "mfcc": librosa.feature.mfcc(S=mel, n_mfcc=20),
        "chroma": librosa.feature.chroma_stft(S=S**2, sr=22050, tuning=0),
        "contrast": contrast(S),
        "centroid": librosa.feature.spectral_centroid(S=S, sr=22050),
        "rolloff": librosa.feature.spectral_rolloff(S=S, sr=22050),
        "zcr": librosa.feature.zero_crossing_rate(y),
        "rms": librosa.feature.rms(y=y),
    }, librosa.feature.tempo(onset_envelope=onset, sr=22050)[0], rounding(S, mel)


def rounding(S, mel):
    """Cells more than 100 dB below the loudest bin of their row. What either
    FFT has there is mostly the rounding of 32-bit floats."""
    frequency = np.arange(1025) * 22050 / 2048
    edges = [0, *(200 * 2.0 ** np.arange(7))]
    quietest = np.array([S[(frequency >= a) & (frequency <= b)].min(axis=0) for a, b in zip(edges, edges[1:])])
    top = S.max(axis=0)
    return {"contrast": quietest < top * 1e-5, "log-mel": mel < 20 * np.log10(top + 1e-10) - 100}


# The largest difference allowed, beyond what half precision loses.
LIMITS = {"log-mel": 0.02, "mfcc": 0.05, "chroma": 1e-3, "contrast": 0.02, "centroid": 0.5, "rolloff": 11, "zcr": 0, "rms": 1e-5}


def check(name, y):
    global failures
    y = y.astype(np.float32)
    y.astype("<f4").tofile(path("in.f32"))
    subprocess.run([FFMPEG, "-v", "error", "-y", "-f", "f32le", "-ar", "22050", "-ac", "1", "-i", path("in.f32"),
                    "-c:a", "pcm_f32le", path("in.wav")], check=True)
    run = subprocess.run([HOST, "--none", "--rate", "0", "--features", path("out.bin"), path("in.wav")], capture_output=True)
    result = json.loads(run.stdout.decode().splitlines()[1])
    got = np.fromfile(path("out.bin"), "<f2").reshape(-1, COLUMNS)
    want, tempo, excused = expected(y)
    rows = want["rms"].shape[1]
    ok = run.returncode == 0 and got.shape[0] == rows == result["features"]["rows"]
    loud = want["rms"][0] > 1e-4
    details, skipped, start = [], [], 0
    for group, values in want.items():
        part = got[:, start : start + len(values)].T.astype(np.float64)
        start += len(values)
        if not ok:
            break
        half = values.astype(np.float16).astype(np.float64)
        error = np.abs(part - half) - np.spacing(np.abs(half).astype(np.float16)).astype(np.float64)
        if group in excused:
            error[excused[group]] = 0
            skipped.append(f"{excused[group][:, loud].mean():.1%}" if loud.any() else "-")
        worst = max(error[:, loud].max(), 0) if loud.any() else 0
        if worst > LIMITS[group]:
            ok = False
            details.append(f"{group} off by {worst:.3g}")
    if abs(result["tempo"] - tempo) > 0.01:
        ok = False
        details.append(f"tempo {result['tempo']} instead of {tempo}")
    failures += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {name:28} {rows} rows, {loud.mean():.0%} not silent, {tempo:.1f} bpm, {'/'.join(skipped)} excused  {'; '.join(details)}", flush=True)


rng = np.random.default_rng(1)
t = np.arange(22050 * 20) / 22050
check("noise", rng.normal(0, 0.1, len(t)))
check("tone", 0.5 * np.sin(2 * np.pi * 440 * t) + rng.normal(0, 1e-3, len(t)))
check("clicks at 128 bpm", (np.exp(-60 * (t % (60 / 128))) * rng.normal(0, 0.5, len(t))) + rng.normal(0, 1e-3, len(t)))
check("negative offset", rng.normal(0, 0.01, 5000) - 0.3)
check("silence", np.zeros(30000))
for count in (1, 511, 512, 1023, 1024, 1025, 2048, 5000):
    check(f"{count} samples", rng.normal(0, 0.1, count))
for file in sys.argv[4:]:
    out = subprocess.run([FFMPEG, "-v", "error", "-i", file, "-ar", "22050", "-ac", "1", "-f", "f32le", "-"], capture_output=True)
    check(os.path.basename(file), np.frombuffer(out.stdout, "<f4"))

print(f"{failures} failures")
sys.exit(failures > 0)
