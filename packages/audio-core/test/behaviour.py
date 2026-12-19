"""What the core does besides decoding: progress, limits, damage, cancelling.

  python3 behaviour.py <host> <ffmpeg> <work dir>

Best run with a host built with AddressSanitizer, and again with one built
with ThreadSanitizer.
"""
import json
import os
import random
import subprocess
import sys

import numpy as np

HOST, FFMPEG, DIR = sys.argv[1:4]
failures = 0


def sh(*args):
    return subprocess.run([str(a) for a in args], capture_output=True)


def host(*args):
    run = sh(HOST, *args)
    reports = [l for l in run.stderr.decode(errors="replace").splitlines() if "ERROR: " in l or "WARNING: " in l or "runtime error" in l]
    if reports:
        check("sanitizer", False, reports[0])
    lines = run.stdout.decode().splitlines()
    return run.returncode, lines


def check(name, ok, detail=""):
    global failures
    failures += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {name:46} {detail}", flush=True)


def file(name):
    return os.path.join(DIR, name)


def ffmpeg(*args):
    run = sh(FFMPEG, "-v", "error", "-y", *args)
    if run.returncode:
        raise RuntimeError(run.stderr.decode()[-500:])
    return run.stdout


os.makedirs(DIR, exist_ok=True)
NOISE = "0.3*sin(2*PI*330*t)+0.4*exp(-12*mod(t\\,0.4))*(random(0)*2-1)|0.3*sin(2*PI*440*t)*(0.5+0.5*sin(3*t))"
ffmpeg("-f", "lavfi", "-i", f"aevalsrc={NOISE}:s=44100:d=47", "-c:a", "pcm_s16le", file("47.wav"))
ffmpeg("-i", file("47.wav"), "-c:a", "libfdk_aac", file("47.m4a"))
ffmpeg("-i", file("47.wav"), "-c:a", "libfdk_aac", "-f", "adts", file("47.aac"))
ffmpeg("-i", file("47.wav"), "-c:a", "flac", file("47.flac"))

# --- Output does not depend on how the work is divided
outputs = []
for n in (1, 2, 4, 8):
    host("--encoders", n, file("47.wav"), file("out.mp4"))
    outputs.append(open(file("out.mp4"), "rb").read())
check("same output with 1, 2, 4 and 8 encoders", len(outputs[0]) > 500000 and len(set(outputs)) == 1)

# --- Laid out for encryption in parts. layout.py has the details
laid_out = []
for n in (1, 8):
    code, _ = host("--encoders", n, "--part-size", 500000, file("47.wav"), file("parts.mp4"))
    laid_out.append(open(file("parts.mp4"), "rb").read())
pcm = lambda name: ffmpeg("-i", file(name), "-f", "s16le", "-")
check("laid out, it decodes to the same audio", code == 0 and laid_out[0] == laid_out[1] and len(laid_out[0]) > len(outputs[0])
      and pcm("parts.mp4") == pcm("out.mp4"), f"{len(outputs[0])} bytes, laid out {len(laid_out[0])}")
code, lines = host("--part-size", 100000, file("47.wav"), "/dev/null")
check("a fragment that does not fit a part", code == 16, lines[-1])

# --- Lengths around the edges of blocks, frames and segments
for samples in (1, 100, 1023, 1024, 1025, 16383, 16384, 16385, 442367, 442368, 442369, 442368 + 16384, 2 * 442368):
    ffmpeg("-i", file("47.wav"), "-af", f"atrim=end_sample={samples}", "-c:a", "pcm_s16le", file("cut.wav"))
    code, lines = host("--points", 100, "--measure", file("cut.wav"), file("cut.mp4"))
    got = len(ffmpeg("-i", file("cut.mp4"), "-f", "s16le", "-")) // 4
    ffmpeg("-i", file("cut.wav"), "-c:a", "libfdk_aac", "-b:a", "160k", "-movflags", "cmaf", "-frag_duration", "10000000", file("ref.mp4"))
    want = len(ffmpeg("-i", file("ref.mp4"), "-f", "s16le", "-")) // 4
    duration = json.loads(lines[1]).get("duration", 0) if code == 0 else 0
    check(f"{samples} samples", code == 0 and got == want and abs(duration * 44100 - samples) < 0.1, f"decodes to {got}")

# --- Progress
for name in ("47.wav", "47.m4a", "47.aac", "47.flac"):
    code, lines = host("--progress", file(name), "/dev/null")
    percents = [int(l.split()[1]) for l in lines if l.startswith("progress")]
    check(f"progress of {name}", code == 0 and percents == sorted(percents) and percents[-1] <= 99 and len(percents) > 3,
          " ".join(map(str, percents))[:90])
code, lines = host("--progress", "--stream", file("47.aac"), "/dev/null")
percents = [l for l in lines if l.startswith("progress")]
# It is known once everything has been read.
check("progress of a stream of unknown length", percents[0] == "progress -1", " ".join(percents)[:60])

# --- Length limit
check("too long", host("--max-seconds", 40, file("47.aac"), "/dev/null")[0] == 14)
check("not too long", host("--max-seconds", 48, file("47.aac"), "/dev/null")[0] == 0)

# --- The format changes halfway
wav = lambda rate, channels: ffmpeg("-i", file("47.wav"), "-t", "5", "-ar", rate, "-ac", channels, "-c:a", "libfdk_aac", "-f", "adts", "-")
open(file("change.aac"), "wb").write(wav(44100, 2) + wav(22050, 1) + wav(48000, 2))
code, lines = host("--points", 100, file("change.aac"), "/dev/null")
check("sample rate and channels change", code == 0 and abs(json.loads(lines[1])["duration"] - 15) < 0.3, lines[1] if code == 0 else code)

# --- Recorder takes, as useFFmpeg.ts normalizes them
raw = file("take.raw")
ffmpeg("-i", file("47.wav"), "-af", "volume=-20dB", "-ar", 48000, "-f", "s16le", raw)
host("--raw", "s16le:48000:2", "--pcm", "s16", "--rate", 48000, "--loudnorm", raw, file("take.out"))
got = np.fromfile(file("take.out"), "<i2").astype(float)
want = np.frombuffer(ffmpeg("-f", "s16le", "-ac", 2, "-ar", 48000, "-i", raw, "-f", "s16le", "-c:a", "pcm_s16le",
                            "-filter:a", "loudnorm=I=-14:TP=-1.5:LRA=11", "-ar", 48000, "-"), "<i2").astype(float)
check("loudnorm equals the command line", len(got) == len(want) and np.abs(got - want).max() <= 2,
      f"length {len(got) - len(want):+d}, largest difference {np.abs(got[:len(want)] - want[:len(got)]).max():.0f} of 32768")

# --- Damage
random.seed(1)
counts = {}
for name in ("47.wav", "47.m4a", "47.aac", "47.flac"):
    good = open(file(name), "rb").read()
    for kind in ("truncated", "corrupted"):
        for _ in range(6):
            data = bytearray(good[: random.randrange(len(good))] if kind == "truncated" else good)
            if kind == "corrupted":
                for _ in range(40):
                    data[random.randrange(len(data))] = random.randrange(256)
            open(file("bad"), "wb").write(data)
            code, _ = host("--points", 100, "--measure", file("bad"), "/dev/null")
            counts[code] = counts.get(code, 0) + 1
check("damaged files end with a result or an error", set(counts) <= {0, 12, 16}, str(counts))
open(file("bad"), "wb").write(b"")
check("empty file", host(file("bad"), "/dev/null")[0] == 12)
open(file("bad"), "wb").write(random.randbytes(200000))
check("random bytes", host(file("bad"), "/dev/null")[0] in (12, 0))

# --- Cancelling, at random moments. The last one decides the exit status.
for flags in ([], ["--unread"], ["--part-size", "500000"], ["--part-size", "500000", "--unread"], ["--features", "/dev/null"], ["--features", "/dev/null", "--unread"], ["--stream"], ["--pcm", "s16", "--loudnorm"], ["--none"]):
    for longest in (3000, 300000):
        code, _ = host("--points", 1800, "--measure", *flags, "--cancel-after", longest, "--repeat", 60, file("47.flac"), "/dev/null")
        check(f"60 cancels within {longest // 1000} ms {' '.join(flags)}", code in (0, 11), f"exit {code}")

print(f"{failures} failures")
sys.exit(failures > 0)
