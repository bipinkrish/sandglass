#!/usr/bin/env python3
"""Pack and unpack speed with 1 thread and with the automatic thread counts.

    python3 bench_threads.py BASE [LEVEL ...]     # BASE/sample from make_sample.py
"""
import os
import re
import shutil
import subprocess
import sys
import time

from common import SG, MiB

BASE = os.path.abspath(sys.argv[1])
LEVELS = [int(x) for x in sys.argv[2:]] or [1, 5, 6, 8, 9]
RUN = os.path.join(BASE, "run")

for level in LEVELS:
    for threads, uthreads in ((1, 1), (0, 0)):       # 0: automatic
        shutil.rmtree(RUN, ignore_errors=True)
        os.makedirs(RUN)
        subprocess.check_call(["cp", "-pR", os.path.join(BASE, "sample"), RUN])
        subprocess.check_call(["sync"])
        t = time.time()
        out = subprocess.check_output(SG + ["pack", "sample", "--delete", "-l", str(level),
                                            "-T", str(threads)], cwd=RUN, text=True)
        tp = time.time() - t
        used = re.search(r"(\d+) threads?", out).group(1)
        size = os.path.getsize(os.path.join(RUN, "sample.sand"))
        t = time.time()
        subprocess.check_call(SG + ["unpack", "sample.sand", "--delete", "-q",
                                    "-T", str(uthreads)], cwd=RUN)
        tu = time.time() - t
        print("level %d, threads pack %s / unpack %s: archive %.1f MiB, "
              "pack %.1f s, unpack %.1f s"
              % (level, used, uthreads or "auto", size / MiB, tp, tu), flush=True)
shutil.rmtree(RUN, ignore_errors=True)
