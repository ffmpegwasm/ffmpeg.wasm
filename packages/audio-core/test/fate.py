"""Opens every file of the FATE suite twice with the native host, as a file and
as a stream, and checks that the stream gives what the file gives, or fails
with needs-seek. needs-seek is only right when the file works, and seeking is
what it needs.

  python3 fate.py <host> [<fate dir>] [<results.jsonl>]

<fate dir> is what fate.sh downloaded, test/fate by default. Prints what is
wrong, and fails when something is wrong that is not known to be.
"""
import json
import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

HOST = sys.argv[1]
DIR = sys.argv[2] if len(sys.argv) > 2 else os.path.join(os.path.dirname(__file__), "fate")
OUT = sys.argv[3] if len(sys.argv) > 3 else None

NEEDS_SEEK = -3

# Wrong, and why. As of December 2026, with a native build without fdk-aac.
KNOWN = {
    # FFmpeg's MP4 demuxer misses part of the last fragment on a stream.
    "mov/aac-fragmented-v1.mov": "short",
    # These fail as files too, but look like files that need seeking.
    "caf/aac-empty.caf": "needs-seek",
    "caf/opus-4ch.caf": "needs-seek",
    "lossless-audio/als_09_512ch2k16b.mp4": "needs-seek",
    # Small files that FFmpeg's probe only takes once it sees where they end.
    "aac/id3v1.aac": "unsupported",
    "dts/dtsx_7.1.4_24bit.dts": "unsupported",
    "truehd/atmos.thd": "unsupported",
    "truehd/spdifenc-branch-padding.thd": "unsupported",
    "truehd/ticket-1726-monocut.thd": "unsupported",
}


def run(path, stream):
    args = [HOST, "--none", "--measure"] + (["--stream"] if stream else []) + [path]
    try:
        done = subprocess.run(args, capture_output=True, text=True, errors="replace", timeout=120)
    except subprocess.TimeoutExpired:
        return {"status": "timeout"}
    lines = [line for line in done.stdout.splitlines() if line.startswith("{")]
    result = json.loads(lines[-1]) if lines else {"status": "crash", "error": done.stderr[-200:]}
    return {"status": result["status"], "duration": result.get("duration"), "loudness": result.get("loudness")}


def same(a, b):
    return a["status"] == b["status"] == 0 and abs(a["duration"] - b["duration"]) < 0.05 and \
        (a["loudness"] == b["loudness"] or abs((a["loudness"] or 0) - (b["loudness"] or 0)) < 0.05)


def judge(name):
    path = os.path.join(DIR, name)
    file, stream = run(path, False), run(path, True)
    if file["status"] in ("timeout", "crash") or stream["status"] in ("timeout", "crash"):
        wrong = "crash or timeout"
    elif same(file, stream):
        wrong = None
    elif file["status"] == 0:
        wrong = None if stream["status"] == NEEDS_SEEK else "short" if stream["status"] == 0 else "unsupported"
    else:
        wrong = "needs-seek" if stream["status"] == NEEDS_SEEK else None
    return {"name": name, "file": file, "stream": stream, "wrong": wrong}


with open(os.path.join(DIR, "list.json")) as f:
    names = json.load(f)
with ThreadPoolExecutor(os.cpu_count()) as pool:
    results = list(pool.map(judge, names))
if OUT:
    with open(OUT, "w") as f:
        f.writelines(json.dumps(r) + "\n" for r in results)

counts = {}
for r in results:
    key = "streams as the file" if same(r["file"], r["stream"]) else \
        f"file {r['file']['status']}, stream {r['stream']['status']}"
    counts[key] = counts.get(key, 0) + 1
for key, count in sorted(counts.items(), key=lambda item: -item[1]):
    print(f"{count:5}  {key}")

surprises = 0
for r in results:
    known = KNOWN.get(r["name"])
    if r["wrong"] and r["wrong"] != known:
        surprises += 1
        print(f"WRONG  {r['name']}: {r['wrong']}, file {r['file']}, stream {r['stream']}")
    elif known and not r["wrong"]:
        print(f"FIXED  {r['name']}: was {known}, remove it from KNOWN")
print(f"{len(results)} files, {sum(1 for r in results if r['wrong'])} wrong, {surprises} not known to be")
sys.exit(1 if surprises else 0)
