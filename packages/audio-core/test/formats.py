"""Decodes one sample of every format that can be made here, and compares it
with what the ffmpeg command line makes of it.

  python3 formats.py <host> <ffmpeg> <work dir> [<samples dir>]

<host> is the native build of host.c, <ffmpeg> a full native build. Samples of
formats FFmpeg cannot write are taken from <samples dir>, such as a copy of
some of https://fate-suite.ffmpeg.org/.
"""
import json
import os
import subprocess
import sys

import numpy as np

HOST, FFMPEG, DIR = sys.argv[1:4]
failures = 0

# name: encoder arguments. Only formats FFmpeg itself can write.
SAMPLES = {
    "pcm_s16.wav": "-c:a pcm_s16le", "pcm_u8.wav": "-c:a pcm_u8", "pcm_s24.wav": "-c:a pcm_s24le",
    "pcm_f32.wav": "-c:a pcm_f32le", "pcm_f64.wav": "-c:a pcm_f64le", "alaw.wav": "-c:a pcm_alaw",
    "ima.wav": "-c:a adpcm_ima_wav", "ms.wav": "-c:a adpcm_ms", "96k.wav": "-c:a pcm_s24le -ar 96000",
    "8k-mono.wav": "-c:a pcm_s16le -ar 8000 -ac 1", "5.1.wav": "-c:a pcm_s16le -ac 6",
    "pcm.w64": "-c:a pcm_s16le", "pcm.aiff": "-c:a pcm_s16be", "pcm.caf": "-c:a pcm_s16be",
    "alac.caf": "-c:a alac", "ima.caf": "-c:a adpcm_ima_qt", "pcm.au": "-c:a pcm_s16be",
    "flac.flac": "-c:a flac", "flac.ogg": "-c:a flac", "vorbis.ogg": "-c:a vorbis -strict -2",
    "opus.opus": "-c:a opus -strict -2 -ar 48000", "opus.mka": "-c:a opus -strict -2 -ar 48000",
    "opus.webm": "-c:a opus -strict -2 -ar 48000",
    "aac.m4a": "-c:a libfdk_aac", "aac-faststart.m4a": "-c:a libfdk_aac -movflags faststart",
    "aac-frag.mp4": "-c:a libfdk_aac -movflags frag_keyframe+empty_moov -frag_duration 1000000",
    "aac-he.m4a": "-c:a libfdk_aac -profile:a aac_he -b:a 64k",
    "aac-he2.m4a": "-c:a libfdk_aac -profile:a aac_he_v2 -b:a 32k",
    "aac-ld.m4a": "-c:a libfdk_aac -profile:a aac_ld", "aac-eld.m4a": "-c:a libfdk_aac -profile:a aac_eld",
    "aac-eld-sbr.m4a": "-c:a libfdk_aac -profile:a aac_eld -eld_sbr 1 -b:a 64k",
    "aac.aac": "-c:a libfdk_aac -f adts", "alac.m4a": "-c:a alac", "ac3.ac3": "-c:a ac3", "eac3.eac3": "-c:a eac3",
    "dts.dts": "-c:a dca -strict -2", "truehd.thd": "-c:a truehd -strict -2 -ar 48000",
    "mp2.mp2": "-c:a mp2", "wma1.wma": "-c:a wmav1", "wma2.wma": "-c:a wmav2",
    "wv.wv": "-c:a wavpack", "tta.tta": "-c:a tta", "ra144.rm": "-c:a real_144 -ar 8000 -ac 1",
    "pcm.avi": "-c:a pcm_s16le", "aac.mov": "-c:a libfdk_aac",
}
# What cannot be read front to back, and has to be refused as a stream.
NEEDS_SEEK = {"aac.m4a", "aac-he.m4a", "aac-he2.m4a", "aac-ld.m4a", "aac-eld.m4a", "aac-eld-sbr.m4a",
              "alac.m4a", "aac.mov", "alac.caf"}


def sh(*args):
    return subprocess.run(args, capture_output=True)


def decode_cli(path, channels, stream, codec=None):
    """With the decoder the core chose, where that is not the one ffmpeg would."""
    decoder = ["-c:a", codec, "-drc_level", "-2", "-drc_effect", "0"] if codec == "libfdk_aac" else []
    with open(path, "rb") as file:
        out = subprocess.run([FFMPEG, "-v", "error", *decoder, "-i", "pipe:0" if stream else path, "-map", "0:a:0",
                              "-af", "aresample=44100", "-f", "f32le", "-"], stdin=file, capture_output=True)
    return np.frombuffer(out.stdout, np.float32).reshape(-1, channels)


def report(name, ok, detail):
    global failures
    failures += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {name:20} {detail}", flush=True)


def check(name, path, *flags):
    out = os.path.join(DIR, "out.f32")
    run = sh(HOST, "--pcm", "f32", *flags, path, out)
    lines = [json.loads(line) for line in run.stdout.decode().splitlines()]
    if run.returncode:
        if not len(decode_cli(path, 1, "--stream" in flags)):
            report(name, True, "refused, and by ffmpeg too")
            return
        report(name, False, f"exit {run.returncode} {lines} {run.stderr.decode()[-300:]}")
        return
    info, result = lines
    got = np.fromfile(out, np.float32).reshape(-1, result["channels"])
    want = decode_cli(path, result["channels"], "--stream" in flags, info["codec"])
    n = min(len(got), len(want))
    error = np.sqrt(np.mean((got[:n] - want[:n]) ** 2)) if n else 9
    ok = n > 0 and abs(len(got) - len(want)) <= 2 and error < 1e-4
    report(name, ok, f"{info['format'][:12]:12} {info['codec']:14} {result['duration']:.3f} s, "
                     f"length {len(got) - len(want):+d}, error {error:.1e}")


os.makedirs(DIR, exist_ok=True)
source = os.path.join(DIR, "source.wav")
sh(FFMPEG, "-v", "error", "-y", "-f", "lavfi", "-i",
   "aevalsrc=0.3*sin(2*PI*330*t)+0.2*exp(-9*mod(t\\,0.4))*(random(0)*2-1)|0.3*sin(2*PI*440*t)*(0.5+0.5*sin(3*t)):s=44100:d=6",
   "-c:a", "pcm_s16le", source)

def check_both(name, path):
    check(name, path)
    code = sh(HOST, "--pcm", "f32", "--stream", path, "/dev/null").returncode
    if code == 13:
        report(name + " stream", name in NEEDS_SEEK or name not in SAMPLES, "refused: needs seeking")
    else:
        check(name + " stream", path, "--stream")


for name, args in SAMPLES.items():
    path = os.path.join(DIR, name)
    made = sh(FFMPEG, "-v", "error", "-y", "-i", source, *args.split(), path)
    if made.returncode:
        report(name, False, "could not be made: " + made.stderr.decode()[-200:])
        continue
    check_both(name, path)

for name in sorted(os.listdir(sys.argv[4]) if len(sys.argv) > 4 else []):
    check_both(name, os.path.join(sys.argv[4], name))

print(f"{failures} failures")
sys.exit(failures > 0)
