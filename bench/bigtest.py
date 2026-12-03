#!/usr/bin/env python3
"""Large real-disk test: pack and unpack on a nearly full filesystem while
being killed with SIGKILL at set times.

    bigtest.py NAME MOUNTPOINT SOURCE LEVEL "pack kill times" "unpack kill times"

Writes bigtest-NAME.log and bigtest-NAME.json to the current folder
(or to $OUT).
"""
import json
import os
import signal
import subprocess
import sys
import threading
import time

from common import SG, MiB, snapshot, diff

name, mount, src, level = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]
pack_kills = [float(x) for x in sys.argv[5].split()]
unpack_kills = [float(x) for x in sys.argv[6].split()]
arc = src.rstrip("/") + ".sand"
EXE = SG
OUT = os.environ.get("OUT", ".")
log_path = os.path.join(OUT, "bigtest-%s.log" % name)
result_path = os.path.join(OUT, "bigtest-%s.json" % name)
log_f = open(log_path, "w")


def log(msg):
    line = "[%s %7.1fs] %s" % (name, time.time() - T_START, msg)
    log_f.write(line + "\n")
    log_f.flush()


def used():
    s = os.statvfs(mount)
    return (s.f_blocks - s.f_bfree) * s.f_frsize


def free():
    s = os.statvfs(mount)
    return s.f_bavail * s.f_frsize


class Monitor(threading.Thread):
    """Samples real filesystem usage 20 times a second."""

    def __init__(self):
        super().__init__(daemon=True)
        self.peak = 0
        self.min_free = 1 << 62
        self.stop = False

    def run(self):
        while not self.stop:
            self.peak = max(self.peak, used())
            self.min_free = min(self.min_free, free())
            time.sleep(0.05)


def run_with_kills(cmd, kills):
    """Run cmd; SIGKILL it after each delay in `kills`, then run it again."""
    killed = 0
    for delay in kills:
        p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        try:
            p.wait(timeout=delay)
            out = p.stdout.read().decode(errors="replace").strip()
            log("finished before the planned kill (exit %d) %s" % (p.returncode, out))
            if p.returncode != 0:
                raise SystemExit("command failed: %s" % out)
            return killed
        except subprocess.TimeoutExpired:
            p.send_signal(signal.SIGKILL)
            p.wait()
            killed += 1
            a = os.path.getsize(arc) if os.path.exists(arc) else 0
            log("KILLED -9 after %.0fs; archive is %.1f MiB, disk free %.1f MiB"
                % (delay, a / MiB, free() / MiB))
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    out = p.stdout.decode(errors="replace").strip()
    log("exit %d: %s" % (p.returncode, out.replace("\n", " | ")))
    if p.returncode != 0:
        raise SystemExit("command failed: %s" % out)
    return killed


T_START = time.time()
res = {"name": name, "level": int(level)}
log("taking checksums of the original")
want = snapshot(src)
res["items"] = len(want)
res["bytes"] = sum(v[3] for v in want.values() if v[0] == "F")
os.sync()
base = used()
res["free_before_MiB"] = free() / MiB
log("original: %d items, %.1f MiB; disk free %.1f MiB"
    % (len(want), res["bytes"] / MiB, free() / MiB))

mon = Monitor()
mon.start()
t = time.time()
res["pack_kills"] = run_with_kills(EXE + ["pack", src, "--delete", "-l", level, "-q"], pack_kills)
res["pack_seconds"] = time.time() - t
mon.stop = True
mon.join()
res["pack_peak_over_original_MiB"] = (mon.peak - base) / MiB
res["pack_min_free_MiB"] = mon.min_free / MiB
assert not os.path.exists(src), "source still exists"
res["archive_bytes"] = os.path.getsize(arc)
log("packed: archive %.1f MiB; peak disk above original %+.2f MiB; least free %.1f MiB"
    % (res["archive_bytes"] / MiB, res["pack_peak_over_original_MiB"],
       res["pack_min_free_MiB"]))

mon = Monitor()
mon.start()
t = time.time()
res["unpack_kills"] = run_with_kills(EXE + ["unpack", arc, "--delete", "-q"], unpack_kills)
res["unpack_seconds"] = time.time() - t
mon.stop = True
mon.join()
os.sync()
res["unpack_peak_over_original_MiB"] = (mon.peak - base) / MiB
res["unpack_min_free_MiB"] = mon.min_free / MiB
res["used_after_minus_before_MiB"] = (used() - base) / MiB
assert not os.path.exists(arc), "archive still exists"
log("unpacked; peak disk above original %+.2f MiB; least free %.1f MiB"
    % (res["unpack_peak_over_original_MiB"], res["unpack_min_free_MiB"]))

log("taking checksums of the result")
got = snapshot(src)
d = diff(want, got)
res["differences"] = len(d)
for row in d[:10]:
    log("DIFF %r" % (row,))
log("RESULT: %s" % ("IDENTICAL" if not d else "%d DIFFERENCES" % len(d)))
json.dump(res, open(result_path, "w"), indent=1)
log("done")
