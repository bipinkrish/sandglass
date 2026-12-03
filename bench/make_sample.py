#!/usr/bin/env python3
"""Build the ~500 MiB comparison sample used by compare.py on macOS.

Real files (Python stdlib source, man pages, Homebrew binaries and data,
roughly 400 MiB) plus 100 MiB of random bytes standing in for already
compressed media.  Nothing personal is copied.

    python3 make_sample.py DEST        # DEST/sample is created
"""
import glob
import os
import random
import shutil
import subprocess
import sys

SOURCES = [
    "/opt/homebrew/opt/python@3.14/Frameworks/Python.framework/Versions/3.14/lib/python3.14",
    "/usr/share/man",
] + ["/opt/homebrew/Cellar/" + n for n in
     ("gh", "docker", "flyctl", "glib", "gettext", "icu4c@79", "harfbuzz")]

dest = os.path.join(os.path.abspath(sys.argv[1]), "sample")
if os.path.exists(dest):
    sys.exit("%s exists" % dest)
os.makedirs(dest)
for src in SOURCES:
    src = os.path.realpath(src)
    if not os.path.isdir(src):
        print("missing, skipped:", src)
        continue
    name = os.path.basename(src.rstrip("/"))
    # links as links, modes, times; not BSD file flags (system files)
    subprocess.check_call(["rsync", "-rlpt", src + "/", os.path.join(dest, name)])
for p in glob.glob(os.path.join(dest, "**", "__pycache__"), recursive=True):
    shutil.rmtree(p)
# Symlinks that point outside the sample (Homebrew's site-packages link)
# are refused by Apple's unzip; drop them.
for d, ds, fs in os.walk(dest):
    for n in ds + fs:
        p = os.path.join(d, n)
        if os.path.islink(p):
            t = os.path.normpath(os.path.join(d, os.readlink(p)))
            if not t.startswith(dest + os.sep):
                os.unlink(p)
# Info-ZIP unzip and some others cannot restore into read-only folders;
# sandglass can, but the comparison should not hinge on that.
subprocess.check_call(["chmod", "-R", "u+rwX", dest])
rng = random.Random(42)
os.makedirs(os.path.join(dest, "media"))
for i, mb in enumerate([40, 25, 15, 10, 5, 5]):
    with open(os.path.join(dest, "media", "clip%d.bin" % i), "wb") as f:
        for _ in range(mb):
            f.write(rng.randbytes(1 << 20))
n = size = 0
for d, _, fs in os.walk(dest):
    for f in fs:
        st = os.lstat(os.path.join(d, f))
        n += 1
        size += st.st_size
print("%s: %d files, %.1f MiB" % (dest, n, size / 2**20))
