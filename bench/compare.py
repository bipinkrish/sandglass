#!/usr/bin/env python3
"""Side by side: zip, tar+gzip, tar+xz, tar+zstd, real 7-Zip and sandglass on
the same folder.  Prints one table row per tool.

    python3 compare.py BASE [LEVEL ...]

BASE must contain `sample/` (see make_sample.py); scratch work goes in
BASE/run.  Results go to results/compare.json.
Tools that are not installed are skipped.
"""
import json
import os
import shutil
import subprocess
import sys
import time

from common import SG, LEVELS as TABLE, MiB, RESULTS, size_of, snapshot, diff

BASE = os.path.abspath(sys.argv[1])
LEVELS = [int(x) for x in sys.argv[2:]] or [1, 3, 5, 6]
SAMPLE = os.path.join(BASE, "sample")
RUN = os.path.join(BASE, "run")
SEVENZ = shutil.which("7zz") or shutil.which("7z")


def fresh():
    shutil.rmtree(RUN, ignore_errors=True)
    os.makedirs(RUN)
    subprocess.check_call(["cp", "-pR", SAMPLE, RUN])
    os.sync()


def timed(cmd):
    t = time.time()
    subprocess.check_call(cmd, cwd=RUN, shell=isinstance(cmd, str))
    os.sync()
    return time.time() - t


want = snapshot(SAMPLE)
original = size_of(SAMPLE)
rows = []


def record(name, arc_size, tp, tu, extra, threads=1):
    got = snapshot(os.path.join(RUN, "sample"))
    rows.append({"tool": name, "archive": arc_size, "pack_s": tp,
                 "unpack_s": tu, "extra": extra, "threads": threads,
                 "identical": not diff(want, got)})
    print(json.dumps(rows[-1]), flush=True)


# (name, pack, archive file, unpack, threads, needed binary)
tools = [
    ("zip -6 (Deflate)", "zip -q -r -y -6 a.zip sample", "a.zip",
     "unzip -q a.zip", 1, "zip"),
    ("tar + gzip -6 (Deflate)", "tar cf - sample | gzip -6 > a.tgz", "a.tgz",
     "gzip -dc a.tgz | tar xf -", 1, "gzip"),
    ("tar + xz -6 (LZMA2)", "tar cf - sample | xz -6 -T1 > a.txz", "a.txz",
     "xz -dc a.txz | tar xf -", 1, "xz"),
    ("tar + zstd -3", "tar cf - sample | zstd -q -3 -T1 -o a.tzst", "a.tzst",
     "zstd -q -dc a.tzst | tar xf -", 1, "zstd"),
    ("tar + zstd -19", "tar cf - sample | zstd -q -19 -T1 -o a.tzst", "a.tzst",
     "zstd -q -dc a.tzst | tar xf -", 1, "zstd"),
]
if SEVENZ:
    for mx in (5, 7):
        tools.append(("7z -mx%d, 1 thread" % mx,
                      [SEVENZ, "a", "-bd", "-bso0", "-mx%d" % mx, "-mmt1", "-snl",
                       "a.7z", "sample"], "a.7z",
                      [SEVENZ, "x", "-bd", "-bso0", "-snl", "-snld20", "a.7z"], 1, None))
    tools.append(("7z -mx5, all threads",
                  [SEVENZ, "a", "-bd", "-bso0", "-mx5", "-snl", "a.7z", "sample"],
                  "a.7z", [SEVENZ, "x", "-bd", "-bso0", "-snl", "-snld20", "a.7z"],
                  os.cpu_count(), None))

for name, pack, arc, unpack, threads, need in tools:
    if need and not shutil.which(need):
        print("skipped (not installed):", name)
        continue
    fresh()
    tp = timed(pack)
    a = os.path.getsize(os.path.join(RUN, arc))
    shutil.rmtree(os.path.join(RUN, "sample"))      # make room, as a user would
    tu = timed(unpack)
    record(name, a, tp, tu, a, threads)

for level in LEVELS:
    fresh()
    tp = timed(SG + ["pack", "sample", "--delete", "-l", str(level), "-q"])
    a = os.path.getsize(os.path.join(RUN, "sample.sand"))
    tu = timed(SG + ["unpack", "sample.sand", "--delete", "-q"])
    record("sandglass -l %d (%s)" % (level, TABLE[level][0]), a, tp,
           tu, TABLE[level][1])

print()
print("original folder: %.1f MiB" % (original / MiB))
print("%-32s %9s %7s %8s %9s %12s %4s" % ("tool", "archive", "ratio", "pack",
                                          "unpack", "extra disk", "ok"))
for r in rows:
    print("%-32s %7.1f M %6.1f%% %6.1f s %7.1f s %10.1f M %4s"
          % (r["tool"], r["archive"] / MiB, 100.0 * r["archive"] / original,
             r["pack_s"], r["unpack_s"], r["extra"] / MiB,
             "yes" if r["identical"] else "NO"))
json.dump({"original": original, "rows": rows},
          open(os.path.join(RESULTS, "compare.json"), "w"), indent=1)
shutil.rmtree(RUN, ignore_errors=True)
