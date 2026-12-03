#!/usr/bin/env python3
"""How much does each tool actually write to the SSD?  (macOS)

Reads the drive's own counters (IOBlockStorageDriver "Bytes (Write)" and
"Operations (Write)") around a full round trip, as a user would do it:

    pack, delete the original, unpack, delete the archive

with `sync` and a pause after each step so delayed writes are counted.  An
idle period of the same length is measured too and subtracted, so the
background noise of the system is mostly taken out.  Nothing else should
run on the machine meanwhile.

    python3 diskwear.py BASE [RUNS]       # BASE/sample from make_sample.py
"""
import json
import os
import re
import shlex
import shutil
import statistics
import subprocess
import sys
import time

from common import SG, MiB, RESULTS, size_of

BASE = os.path.abspath(sys.argv[1])
RUNS = int(sys.argv[2]) if len(sys.argv) > 2 else 3
SAMPLE = os.path.join(BASE, "sample")
RUN = os.path.join(BASE, "run")
SETTLE = 4
SGCMD = shlex.quote(SG[0])
SEVENZ = shutil.which("7zz") or shutil.which("7z")


def counters():
    out = subprocess.check_output(
        ["ioreg", "-c", "IOBlockStorageDriver", "-r", "-w0", "-d", "1"], text=True)
    b = sum(int(x) for x in re.findall(r'"Bytes \(Write\)"=(\d+)', out))
    o = sum(int(x) for x in re.findall(r'"Operations \(Write\)"=(\d+)', out))
    return b, o


def settle():
    subprocess.check_call(["sync"])
    time.sleep(SETTLE)


def sh(cmd):
    subprocess.check_call(cmd, cwd=RUN, shell=True)


# name, pack, unpack, archive file
TOOLS = [
    ("zip -6", "zip -q -r -y -6 a.zip sample", "unzip -q a.zip", "a.zip"),
    ("tar + zstd -3", "tar cf - sample | zstd -q -3 -o a.tzst",
     "zstd -q -dc a.tzst | tar xf -", "a.tzst"),
]
if SEVENZ:
    TOOLS.append(("7z -mx5", "%s a -bd -bso0 -mx5 -snl a.7z sample" % SEVENZ,
                  "%s x -bd -bso0 -snl -snld20 a.7z" % SEVENZ, "a.7z"))
for lv, extra in (("1", ""), ("5", ""), ("5", " --no-sync"), ("8", "")):
    TOOLS.append(("sandglass -l %s%s" % (lv, extra),
                  "%s pack sample --delete -q -l %s%s" % (SGCMD, lv, extra),
                  "%s unpack sample.sand --delete -q%s" % (SGCMD, extra), None))


def round_trip(pack, unpack, arc):
    shutil.rmtree(RUN, ignore_errors=True)
    os.makedirs(RUN)
    subprocess.check_call(["cp", "-pR", SAMPLE, RUN])
    settle()
    t0 = time.time()
    c0 = counters()
    sh(pack)
    if arc:
        shutil.rmtree(os.path.join(RUN, "sample"))
    settle()
    c1 = counters()
    sh(unpack)
    if arc:
        os.unlink(os.path.join(RUN, arc))
    settle()
    c2 = counters()
    return (c1[0] - c0[0], c1[1] - c0[1], c2[0] - c1[0], c2[1] - c1[1],
            time.time() - t0)


def idle(seconds):
    c0 = counters()
    time.sleep(seconds)
    c1 = counters()
    return (c1[0] - c0[0]) / seconds, (c1[1] - c0[1]) / seconds


original = size_of(SAMPLE)
results = []
for name, pack, unpack, arc in TOOLS:
    runs = []
    for _ in range(RUNS):
        pb, po, ub, uo, secs = round_trip(pack, unpack, arc)
        nb, no = idle(min(secs, 30))           # background rate, same moment
        runs.append({"pack_bytes": pb - nb * secs / 2, "pack_ops": po - no * secs / 2,
                     "unpack_bytes": ub - nb * secs / 2,
                     "unpack_ops": uo - no * secs / 2,
                     "idle_bytes_per_s": nb, "seconds": secs})
    med = {k: statistics.median(r[k] for r in runs) for k in runs[0]}
    results.append({"tool": name, "median": med, "runs": runs})
    print("%-26s pack %7.1f MiB %7d ops | unpack %7.1f MiB %7d ops | idle %.2f MiB/s"
          % (name, med["pack_bytes"] / MiB, med["pack_ops"],
             med["unpack_bytes"] / MiB, med["unpack_ops"],
             med["idle_bytes_per_s"] / MiB), flush=True)

shutil.rmtree(RUN, ignore_errors=True)
print("\noriginal folder: %.1f MiB" % (original / MiB))
print("%-26s %12s %10s %12s %10s %12s" % ("tool", "pack MiB", "pack ops",
                                          "unpack MiB", "unpack ops", "total MiB"))
for r in results:
    m = r["median"]
    print("%-26s %12.1f %10d %12.1f %10d %12.1f"
          % (r["tool"], m["pack_bytes"] / MiB, m["pack_ops"], m["unpack_bytes"] / MiB,
             m["unpack_ops"], (m["pack_bytes"] + m["unpack_bytes"]) / MiB))
json.dump({"original": original, "results": results},
          open(os.path.join(RESULTS, "diskwear-macos.json"), "w"), indent=1)
