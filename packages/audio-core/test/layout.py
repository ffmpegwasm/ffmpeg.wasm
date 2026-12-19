"""The layout, against the one loudyo's server is tested with.

  python3 layout.py <layout program> <loudyo>/test/lib/cbcs/fixtures <work dir>

layouts.json there has the hash of every layout, written by a program of its
own. Best run with a program built with AddressSanitizer.
"""
import hashlib
import json
import os
import struct
import subprocess
import sys

PROGRAM, FIXTURES, DIR = sys.argv[1:4]
os.makedirs(DIR, exist_ok=True)
OUT = os.path.join(DIR, "laid-out.mp4")
failures = 0


def check(name, ok, detail=""):
    global failures
    failures += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {name:46} {detail}", flush=True)


def lay_out(part_size, piece_size, source):
    run = subprocess.run([PROGRAM, str(part_size), str(piece_size), source, OUT], capture_output=True, text=True)
    # A sanitizer's exit status may be that of a layout that failed.
    if "Sanitizer" in run.stderr or "runtime error" in run.stderr:
        check("sanitizer", False, run.stderr.strip().splitlines()[0])
    return run.returncode, run.stderr.strip(), open(OUT, "rb").read()


def made(name, data):
    path = os.path.join(DIR, name)
    with open(path, "wb") as f:
        f.write(data)
    return path


def box(kind, *content):
    content = b"".join(content)
    return struct.pack(">I4s", 8 + len(content), kind) + content


layouts = json.load(open(os.path.join(FIXTURES, "layouts.json")))
for name, expected in layouts.items():
    for want in expected:
        for piece in (1, 7, 65536, 0):
            code, error, data = lay_out(want["partSize"], piece, os.path.join(FIXTURES, name + ".mp4"))
            got = hashlib.sha256(data).hexdigest()
            check(f"{name}, parts of {want['partSize']}, pieces of {piece or 'any size'}",
                  code == 0 and got == want["sha256"] and len(data) == want["bytes"], error)

# --- The edges of a part, with fragments whose size is known
HEAD = box(b"ftyp", b"isom") + box(b"moov")
HEAD_SIZE = len(HEAD) + 97


def fragment(size):
    """One that takes up `size` bytes once it has its gap."""
    moof = lambda offset: box(b"moof", box(b"traf", box(b"trun", struct.pack(">III", 1, 0, offset))))
    start = moof(len(moof(0)) + 8)
    return start + box(b"mdat", bytes(size - 53 - len(start) - 8))


def sizes(data):
    """Of the fragments that were written."""
    found, at = [], HEAD_SIZE
    while at < len(data):
        moof, = struct.unpack_from(">I", data, at)
        mdat, = struct.unpack_from(">I", data, at + moof)
        found.append(moof + mdat)
        at += moof + mdat
    return found


PART = 1000
ROOM = PART - HEAD_SIZE
for name, fragments, want in [
    ("the first fills its part", [ROOM, 300], [ROOM, 300]),
    ("the first leaves room for a box", [ROOM - 8, 300], [ROOM, 300]),
    ("the first leaves 1 byte", [ROOM - 1, 300], None),
    ("the first leaves 7 bytes", [ROOM - 7, 300], None),
    ("the first is too large", [ROOM + 1, 300], None),
    ("a later one fills a part of its own", [300, PART, 300], [ROOM, PART, 300]),
    ("a later one leaves room for a box", [300, PART - 8, 300], [ROOM, PART, 300]),
    ("a later one leaves 7 bytes of a part", [300, PART - 7], None),
    ("a later one is larger than a part", [300, PART + 1], None),
    ("the last is not padded", [300, 300], [300, 300]),
]:
    code, error, data = lay_out(PART, 0, made("edge.mp4", HEAD + b"".join(map(fragment, fragments))))
    check(name, code == 1 if want is None else code == 0 and sizes(data) == want, error or str(sizes(data)))

# --- What the muxer does not write
good = fragment(300)
for name, data in [
    ("an unknown box", HEAD + box(b"sidx") + good),
    ("a moof without its mdat", HEAD + good[:good.index(b"mdat") - 4] + good),
    ("an mdat without its moof", HEAD + box(b"mdat")),
    ("a moof without a traf", HEAD + box(b"moof") + box(b"mdat")),
    ("a trun without an offset", HEAD + box(b"moof", box(b"traf", box(b"trun", bytes(12)))) + box(b"mdat")),
    ("a traf that claims too much", HEAD + box(b"moof", struct.pack(">I4s", 999, b"traf")) + box(b"mdat")),
    ("a box smaller than its header", HEAD + struct.pack(">I4s", 7, b"moof")),
    ("a box of 4 GB", HEAD + struct.pack(">I4s", 0xFFFFFFFF, b"mdat")),
    ("an end inside a box", HEAD + good[:-1]),
]:
    code, error, _ = lay_out(PART, 7, made("bad.mp4", data))
    check(f"refuses {name}", code == 1, error.splitlines()[0] if error else "")

print(f"{failures} failures")
sys.exit(failures > 0)
